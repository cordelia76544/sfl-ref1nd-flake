#!/bin/sh
while true; do
  choice=$("@journalctl@" --system --unit=honk-core.service --lines=200 --no-pager --output=short-iso 2>&1 |
    "@zenity@" --text-info --title="honk 服务日志" --width=850 --height=480 --font=monospace --ok-label=关闭 --extra-button=刷新日志)
  [ "$choice" = 刷新日志 ] || exit 0
done
