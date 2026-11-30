#!/bin/bash
# 由 muhotkey 的长按电源键调用：写完关机动作后让前端退出，
# 由 frontend.sh 按 action=shutdown 执行 dArkOS 的 systemctl poweroff。
set -u
mkdir -p /run/muos
printf 'shutdown\n' >/run/muos/action
printf '0' >/run/muos/safe_quit
pkill -TERM -f '^/opt/muos/frontend/module/muxfrontend' 2>/dev/null || true
