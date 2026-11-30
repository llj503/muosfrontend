#!/bin/bash
# 读取前端写出的 /run/muos/content，按 dArkOS 的 ES 系统定义启动模拟器。
# content 第 7/8/9 行分别是 ROMS 挂载点、系统子目录和文件名。
set -u

MUOS=/opt/muos
CONTENT="${1:-/run/muos/content}"

[ -r "$CONTENT" ] || exit 1

NAME=$(sed -n 1p "$CONTENT")
CORE=$(sed -n 2p "$CONTENT")
SUBDIR=$(sed -n 8p "$CONTENT")
FILE=$(sed -n 9p "$CONTENT")

[ -n "$FILE" ] || exit 1

ROM="/roms/${SUBDIR:+$SUBDIR/}$FILE"

# 从 muOS 前端里再次选中 muOS 入口会嵌套会话，直接忽略
case "$ROM" in
*/ports/muOS.sh) exit 0 ;;
esac

# Z-machine 互动小说（z1-z8/zblorb）：muOS 用 dfrotz + 终端模拟器运行，
# dArkOS 的 ES 没有对应系统，这里直接接管，不经过 es_launch.py。
Z_MACHINE=0
case "$CORE" in
frotz | ext-frotz) Z_MACHINE=1 ;;
*)
	case "$(printf '%s' "$ROM" | tr '[:upper:]' '[:lower:]')" in
	*.z1 | *.z2 | *.z3 | *.z4 | *.z5 | *.z6 | *.z7 | *.z8 | *.zblorb | *.zlb) Z_MACHINE=1 ;;
	esac
	;;
esac

if [ "$Z_MACHINE" -eq 1 ]; then
	[ -x "$MUOS/bin/dfrotz" ] || exit 1
	[ -n "$NAME" ] || NAME=default
	TERM_CFG_DIR="$MUOS/share/info/config/Terminal"
	mkdir -p "$TERM_CFG_DIR" 2>/dev/null
	exec "$MUOS/frontend/module/muxterm" --gl -c "$TERM_CFG_DIR/$NAME.conf" -- "$MUOS/bin/dfrotz" "$ROM"
fi

case "$CORE" in
ext-video)
	exec "$MUOS/frontend/module/muxmedia" "$ROM"
	;;
ext-reader)
	exec "$MUOS/frontend/module/muxreader" "$ROM"
	;;
esac

exec python3 "$MUOS/frontend/es_launch.py" "$ROM" "$CORE"
