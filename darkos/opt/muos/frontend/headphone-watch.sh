#!/bin/sh
# 在 muOS 会话中跟随 RK817 的耳机插孔状态切换 Playback Path。
# ArkOS 的 ogage/brightness-watch 在 muOS 运行时被停用，插拔耳机没人
# 处理；这里每秒读一次只读的 CARD 控件，on=插入→HP，off=拔出→SPK。
while :; do
	JACK=$(amixer -c 0 cget iface=CARD,name='Headphone Jack' 2>/dev/null)
	case "$JACK" in
	*": values=on"*) WANT=HP ;;
	*": values=off"*) WANT=SPK ;;
	*) sleep 1; continue ;;
	esac

	CUR=$(amixer -c 0 sget 'Playback Path' 2>/dev/null |
		sed -n "s/.*Item0: '\([^']*\)'.*/\1/p")
	[ "$CUR" = "$WANT" ] ||
		amixer -q -c 0 sset 'Playback Path' "$WANT" >/dev/null 2>&1

	sleep 1
done
