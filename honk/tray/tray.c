#include <gio/gio.h>
#include <glib-unix.h>
#include <signal.h>
#include <string.h>

#define SNI "org.kde.StatusNotifierItem"
#define MENU "com.canonical.dbusmenu"
#define WATCHER "org.kde.StatusNotifierWatcher"
#define SYSTEMD "org.freedesktop.systemd1"
#define MANAGER SYSTEMD ".Manager"
#define UNIT "honk-core.service"
#define UNIT_PATH "/org/freedesktop/systemd1/unit/honk_2dcore_2eservice"
#define MANAGER_PATH "/org/freedesktop/systemd1"

enum { ROOT, STATUS, START, STOP, RESTART, OPEN, LOGS, QUIT, COUNT };
static const char *labels[COUNT] = {"", "正在读取服务状态…", "启动 honk", "停止 honk",
    "重启 honk", "打开 doona", "查看服务日志", "退出托盘（不停止服务）"};
static gboolean visible[COUNT] = {TRUE, TRUE, FALSE, FALSE, FALSE, TRUE, TRUE, TRUE};
static const char *icon = "honk-stopped";
static GDBusConnection *session, *system_bus;
static GMainLoop *loop;
static const char *url = "http://127.0.0.1:9527/ui/";
static guint revision = 1, pending;
static gboolean busy, logs_open, missing_unit;
static guint action_timer;
static int exit_status;

static void publish(void) {
    g_dbus_connection_emit_signal(session, NULL, "/Menu", MENU, "LayoutUpdated",
        g_variant_new("(ui)", ++revision, ROOT), NULL);
    g_dbus_connection_emit_signal(session, NULL, "/StatusNotifierItem", SNI, "NewIcon", NULL, NULL);
}

static void present(const char *load, const char *state) {
    gboolean loaded = g_str_equal(load, "loaded");
    gboolean active = loaded && g_str_equal(state, "active");
    gboolean failed = loaded && g_str_equal(state, "failed");
    gboolean starting = loaded && g_str_equal(state, "activating");
    gboolean reloading = loaded && g_str_equal(state, "reloading");
    gboolean inactive = loaded && g_str_equal(state, "inactive");
    const char *label = "无法读取服务状态";
    if (g_str_equal(load, "not-found")) label = "未安装 honk 服务";
    else if (active) label = "服务运行中";
    else if (failed) label = "服务启动失败";
    else if (starting) label = "服务启动中…";
    else if (reloading) label = "服务重载中…";
    else if (inactive) label = "服务已停止";
    else if (loaded && g_str_equal(state, "deactivating")) label = "服务停止中…";
    labels[STATUS] = label;
    icon = active ? "honk-running" : failed || (!loaded && !g_str_equal(load,"not-found")) ? "honk-failed" : "honk-stopped";
    visible[START] = inactive || failed;
    visible[STOP] = visible[RESTART] = active || starting || reloading;
}

static gboolean refresh(gpointer unused) {
    pending = 0;
    if (busy) return G_SOURCE_REMOVE;
    const char *load = missing_unit ? "not-found" : "", *state = "";
    g_autoptr(GVariant) reply = NULL, props = NULL;
    if (system_bus)
        reply = g_dbus_connection_call_sync(system_bus, SYSTEMD, UNIT_PATH,
            "org.freedesktop.DBus.Properties", "GetAll", g_variant_new("(s)", SYSTEMD ".Unit"),
            G_VARIANT_TYPE("(a{sv})"), 0, 1500, NULL, NULL);
    if (reply) {
        props = g_variant_get_child_value(reply, 0);
        g_variant_lookup(props, "LoadState", "&s", &load);
        g_variant_lookup(props, "ActiveState", "&s", &state);
    }
    present(load, state);
    publish();
    return G_SOURCE_REMOVE;
}

static void schedule_refresh(void) {
    if (!pending) pending = g_idle_add(refresh, NULL);
}

static void system_signal(GDBusConnection *c, const char *sender, const char *path,
    const char *iface, const char *member, GVariant *args, gpointer data) {
    if (g_str_equal(iface, MANAGER)) {
        if (!g_str_equal(member, "UnitNew") && !g_str_equal(member, "UnitRemoved")) return;
        const char *name;
        g_variant_get_child(args, 0, "&s", &name);
        if (!g_str_equal(name, UNIT)) return;
    }
    schedule_refresh();
}

static void error_dialog(const char *message) {
    g_autoptr(GError) error = NULL;
    g_autoptr(GSubprocess) dialog = g_subprocess_new(0, &error, ZENITY, "--error",
        "--no-markup", "--title=honk", "--text", message, NULL);
    if (!dialog) g_warning("%s: %s", message, error->message);
}

static gboolean action_timeout(gpointer data) {
    action_timer = 0;
    g_subprocess_force_exit(G_SUBPROCESS(data));
    return G_SOURCE_REMOVE;
}

static void action_done(GObject *obj, GAsyncResult *result, gpointer data) {
    g_autofree char *detail = NULL;
    g_autoptr(GError) error = NULL;
    GSubprocess *proc = G_SUBPROCESS(obj);
    if (action_timer) { g_source_remove(action_timer); action_timer = 0; }
    if (!g_subprocess_communicate_utf8_finish(proc, result, NULL, &detail, &error))
        error_dialog(error->message);
    else if (!g_subprocess_get_successful(proc))
        error_dialog(detail && *detail ? detail : "服务操作未完成，请查看日志。");
    busy = FALSE;
    schedule_refresh();
}

static void logs_done(GObject *obj, GAsyncResult *result, gpointer data) {
    g_subprocess_wait_finish(G_SUBPROCESS(obj), result, NULL);
    logs_open = FALSE;
}

static void open_done(GObject *obj, GAsyncResult *result, gpointer data) {
    g_autoptr(GError) error = NULL;
    if (!g_app_info_launch_default_for_uri_finish(result, &error)) error_dialog(error->message);
}

static void activate(int id) {
    if (id <= ROOT || id >= COUNT || !visible[id]) return;
    g_autoptr(GError) error = NULL;
    g_autoptr(GSubprocess) child = NULL;
    switch (id) {
    case STATUS: schedule_refresh(); break;
    case START: case STOP: case RESTART: {
        const char *verbs[] = {"start", "stop", "restart"};
        child = g_subprocess_new(G_SUBPROCESS_FLAGS_STDERR_PIPE, &error, SYSTEMCTL,
            "--system", verbs[id - START], UNIT, NULL);
        if (!child) break;
        busy = TRUE;
        visible[START] = visible[STOP] = visible[RESTART] = FALSE;
        labels[STATUS] = "正在执行操作，必要时请完成权限认证…";
        publish();
        action_timer = g_timeout_add_seconds(180, action_timeout, child);
        g_subprocess_communicate_utf8_async(child, NULL, NULL, action_done, NULL);
        break;
    }
    case OPEN: g_app_info_launch_default_for_uri_async(url, NULL, NULL, open_done, NULL); break;
    case LOGS:
        if (!logs_open) {
            child = g_subprocess_new(0, &error, LOG_VIEWER, NULL);
            if (child) {
                logs_open = TRUE;
                g_subprocess_wait_async(child, NULL, logs_done, NULL);
            }
        }
        break;
    case QUIT: g_main_loop_quit(loop); break;
    }
    if (error) error_dialog(error->message);
}

static GVariant *properties(int id, const gchar **names) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    if (!id) {
        if (!names || !*names || g_strv_contains(names, "children-display"))
            g_variant_builder_add(&b, "{sv}", "children-display", g_variant_new_string("submenu"));
    } else {
        if (!names || !*names || g_strv_contains(names, "label"))
            g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string(labels[id]));
        if (!names || !*names || g_strv_contains(names, "visible"))
            g_variant_builder_add(&b, "{sv}", "visible", g_variant_new_boolean(visible[id]));
        if (!names || !*names || g_strv_contains(names, "enabled"))
            g_variant_builder_add(&b, "{sv}", "enabled", g_variant_new_boolean(TRUE));
    }
    return g_variant_builder_end(&b);
}

static GVariant *layout(int id, int depth, const gchar **names) {
    GVariantBuilder children;
    g_variant_builder_init(&children, G_VARIANT_TYPE("av"));
    if (!id && depth)
        for (int i = 1; i < COUNT; i++)
            g_variant_builder_add(&children, "v", layout(i, 0, names));
    return g_variant_new("(i@a{sv}av)", id, properties(id, names), &children);
}

static gboolean event(GVariant *args) {
    int id;
    const char *name;
    g_variant_get_child(args, 0, "i", &id);
    g_variant_get_child(args, 1, "&s", &name);
    if (id < 0 || id >= COUNT) return FALSE;
    if (g_str_equal(name, "clicked")) activate(id);
    return TRUE;
}

static void method(GDBusConnection *c, const char *sender, const char *path, const char *iface,
    const char *name, GVariant *args, GDBusMethodInvocation *call, gpointer data) {
    GVariant *reply = NULL;
    int id, depth;
    if (g_str_equal(name, "GetLayout")) {
        g_autofree const gchar **names = NULL;
        g_variant_get(args, "(ii^a&s)", &id, &depth, &names);
        if (id >= 0 && id < COUNT) reply = g_variant_new("(u@(ia{sv}av))", revision, layout(id, depth, names));
    } else if (g_str_equal(name, "GetGroupProperties")) {
        g_autoptr(GVariant) ids = NULL;
        g_autofree const gchar **names = NULL;
        g_variant_get(args, "(@ai^a&s)", &ids, &names);
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a(ia{sv})"));
        gsize n = g_variant_n_children(ids);
        for (gsize i = 0; i < (n ? n : COUNT); i++) {
            id = i;
            if (n) g_variant_get_child(ids, i, "i", &id);
            if (id >= 0 && id < COUNT)
                g_variant_builder_add(&b, "(i@a{sv})", id, properties(id, names));
        }
        reply = g_variant_new("(a(ia{sv}))", &b);
    } else if (g_str_equal(name, "GetProperty")) {
        const char *key;
        g_variant_get(args, "(i&s)", &id, &key);
        if (id >= 0 && id < COUNT) {
            g_autoptr(GVariant) props = g_variant_ref_sink(properties(id, NULL));
            g_autoptr(GVariant) value = g_variant_lookup_value(props, key, NULL);
            if (value) reply = g_variant_new("(v)", value);
        }
    } else if (g_str_equal(name, "AboutToShow")) reply = g_variant_new("(b)", FALSE);
    else if (g_str_equal(name, "AboutToShowGroup")) reply = g_variant_new("(aiai)", NULL, NULL);
    else if (g_str_equal(name, "Event") && event(args)) reply = g_variant_new("()");
    else if (g_str_equal(name, "EventGroup")) {
        g_autoptr(GVariant) events = g_variant_get_child_value(args, 0);
        GVariantBuilder errors;
        g_variant_builder_init(&errors, G_VARIANT_TYPE("ai"));
        for (gsize i = 0; i < g_variant_n_children(events); i++) {
            g_autoptr(GVariant) item = g_variant_get_child_value(events, i);
            if (!event(item)) {
                g_variant_get_child(item, 0, "i", &id);
                g_variant_builder_add(&errors, "i", id);
            }
        }
        reply = g_variant_new("(ai)", &errors);
    }
    if (reply) g_dbus_method_invocation_return_value(call, reply);
    else g_dbus_method_invocation_return_error_literal(call, G_DBUS_ERROR,
        G_DBUS_ERROR_INVALID_ARGS, "Unknown item or property");
}

static GVariant *property(GDBusConnection *c, const char *sender, const char *path,
    const char *iface, const char *key, GError **error, gpointer data) {
    if (g_str_equal(key, "Menu")) return g_variant_new_object_path("/Menu");
    if (g_str_equal(key, "ItemIsMenu")) return g_variant_new_boolean(TRUE);
    if (g_str_equal(key, "Version")) return g_variant_new_uint32(3);
    if (g_str_equal(key, "IconName")) return g_variant_new_string(icon);
    if (g_str_equal(key, "IconThemePath")) return g_variant_new_string(ICONS);
    if (g_str_equal(key, "Category")) return g_variant_new_string("ApplicationStatus");
    if (g_str_equal(key, "Status")) return g_variant_new_string(g_str_equal(iface, MENU) ? "normal" : "Active");
    if (g_str_equal(key, "TextDirection")) return g_variant_new_string("ltr");
    return g_variant_new_string("honk");
}

static void watcher_ready(GDBusConnection *c, const char *name, const char *owner, gpointer data) {
    g_dbus_connection_call(c, owner, "/StatusNotifierWatcher", WATCHER, "RegisterStatusNotifierItem",
        g_variant_new("(s)", "/StatusNotifierItem"), NULL, 0, -1, NULL, NULL, NULL);
}

static void system_ready(GDBusConnection *c, const char *name, const char *owner, gpointer data) {
    g_autoptr(GVariant) subscribed = g_dbus_connection_call_sync(c, owner, MANAGER_PATH, MANAGER,
        "Subscribe", NULL, NULL, 0, 1500, NULL, NULL);
    g_autoptr(GError) error = NULL;
    g_autoptr(GVariant) unit = g_dbus_connection_call_sync(c, owner, MANAGER_PATH, MANAGER,
        "RefUnit", g_variant_new("(s)", UNIT), NULL, 0, 1500, NULL, &error);
    g_autofree char *remote_error = error ? g_dbus_error_get_remote_error(error) : NULL;
    missing_unit = g_strcmp0(remote_error, SYSTEMD ".NoSuchUnit") == 0;
    schedule_refresh();
}

static void system_gone(GDBusConnection *c, const char *name, gpointer data) { schedule_refresh(); }
static gboolean quit(gpointer data) { g_main_loop_quit(loop); return G_SOURCE_REMOVE; }

static void acquired(GDBusConnection *c, const char *name, gpointer data) {
    static const GDBusInterfaceVTable table = {.method_call = method, .get_property = property};
    GDBusNodeInfo *node = data;
    g_autoptr(GError) error = NULL;
    session = c;
    if (!g_dbus_connection_register_object(c, "/StatusNotifierItem", node->interfaces[0], &table, NULL, NULL, &error) ||
        !g_dbus_connection_register_object(c, "/Menu", node->interfaces[1], &table, NULL, NULL, &error)) {
        g_printerr("%s\n", error->message);
        exit_status = 1;
        quit(NULL);
        return;
    }
    g_bus_watch_name_on_connection(c, WATCHER, 0, watcher_ready, NULL, NULL, NULL);
    system_bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
    if (system_bus) {
        g_dbus_connection_signal_subscribe(system_bus, SYSTEMD, "org.freedesktop.DBus.Properties",
            "PropertiesChanged", UNIT_PATH, SYSTEMD ".Unit", 0, system_signal, NULL, NULL);
        g_dbus_connection_signal_subscribe(system_bus, SYSTEMD, MANAGER, NULL, MANAGER_PATH,
            UNIT, 0, system_signal, NULL, NULL);
        g_bus_watch_name_on_connection(system_bus, SYSTEMD, 0, system_ready, system_gone, NULL, NULL);
    }
    schedule_refresh();
}

static void lost(GDBusConnection *c, const char *name, gpointer data) {
    if (!c) { g_printerr("Session bus unavailable\n"); exit_status = 1; }
    quit(NULL);
}

int main(int argc, char **argv) {
    char *custom_url = NULL;
    GOptionEntry options[] = {{"ui-url", 0, 0, G_OPTION_ARG_STRING, &custom_url, "doona URL", "URL"}, {0}};
    g_autoptr(GOptionContext) ctx = g_option_context_new(NULL);
    g_option_context_add_main_entries(ctx, options, NULL);
    g_autoptr(GError) error = NULL;
    if (!g_option_context_parse(ctx, &argc, &argv, &error)) { g_printerr("%s\n", error->message); return 2; }
    if (custom_url) url = custom_url;
    g_autoptr(GUri) uri = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
    if (!uri || !g_uri_get_host(uri) || !*g_uri_get_host(uri) ||
        (g_ascii_strcasecmp(g_uri_get_scheme(uri), "http") && g_ascii_strcasecmp(g_uri_get_scheme(uri), "https"))) {
        g_printerr("Expected an HTTP(S) URL with a host\n"); return 2;
    }
    g_autofree char *xml = NULL;
    if (!g_file_get_contents(TRAY_XML, &xml, NULL, &error)) { g_printerr("%s\n", error->message); return 1; }
    g_autoptr(GDBusNodeInfo) node = g_dbus_node_info_new_for_xml(xml, &error);
    if (!node) { g_printerr("%s\n", error->message); return 1; }
    loop = g_main_loop_new(NULL, FALSE);
    g_unix_signal_add(SIGTERM, quit, NULL);
    g_unix_signal_add(SIGINT, quit, NULL);
    g_bus_own_name(G_BUS_TYPE_SESSION, "io.github.cordelia76544.HonkTray", G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,
        NULL, acquired, lost, node, NULL);
    g_main_loop_run(loop);
    return exit_status;
}
