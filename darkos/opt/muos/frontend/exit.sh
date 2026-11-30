#!/bin/bash
# 由 muhotkey 的组合键调用：先写好返回动作，再让前端立即退出。
# safe_quit 只在模块之间的循环里检查，muxlaunch 等模块内部不会轮询，
# 因此和 muOS 自己的 quit.sh 一样用 SIGTERM 触发前端的 quit_watchdog，
# 保证任意界面都能马上退出并回到 ES。
set -u
mkdir -p /run/muos
printf 'exit\n' >/run/muos/action
printf '0' >/run/muos/safe_quit
pkill -TERM -f '^/opt/muos/frontend/module/muxfrontend' 2>/dev/null || true