set -eu
name=io.github.cordelia76544.HonkTray
if "$1" --ui-url file:///tmp; then exit 1; fi
"$1" --ui-url https://localhost/ui/ &
pid=$!
trap 'kill "$pid" 2>/dev/null || true' EXIT
gdbus wait --session --timeout 5 "$name"
menu() {
    gdbus call --session --dest "$name" --object-path /Menu --method "com.canonical.dbusmenu.$1" -- "${@:2}"
}
menu GetLayout 0 -1 '[]' | grep -F '查看服务日志'
menu GetGroupProperties '[5,6]' "['label']" | grep -F '打开 doona'
menu GetProperty 6 label | grep -F '查看服务日志'
"$1" # A second invocation exits and leaves the first running.
menu Event 7 clicked '<0>' 0
wait "$pid"
trap - EXIT
