#!/bin/bash
# MustardOS 前端在 dArkOS 上的会话入口，安装为 /opt/muos/frontend/frontend.sh。
# ES 持有 DRM master，先停 ES，再以 KMS/DRM 直接运行前端；选中的游戏交给
# /opt/muos/frontend/launch.sh 按 dArkOS 自己的 ES 命令定义启动。
set -u

MUOS=/opt/muos
RUN=/run/muos
FRONTEND=$MUOS/frontend/module/muxfrontend
LAUNCH=$MUOS/frontend/launch.sh
LOG=$RUN/log/frontend.log

# 由 muos-frontend.service 设置；从 ES Ports 打开的临时会话不设置
SERVICE_MODE=${MUOS_SERVICE:-0}
FALLBACK_ES=0

# SDL2 需要板级手柄映射；rk3562-joystick 的物理 A/B 与逻辑相反
export SDL_GAMECONTROLLERCONFIG="1900a4dd726b333536322d6a6f797300,rk3562-joystick,a:b1,b:b0,x:b2,y:b3,back:b8,start:b9,guide:b10,misc1:b17,leftstick:b11,rightstick:b12,dpup:b13,dpdown:b14,dpleft:b15,dpright:b16,leftshoulder:b4,rightshoulder:b5,lefttrigger:a2,righttrigger:a5,leftx:a0,lefty:a1,rightx:a3,righty:a4,platform:Linux,"
export SDL_AUDIODRIVER=alsa
export SDL_VIDEODRIVER=${MUOS_SDL_VIDEO:-kmsdrm}

GOV_CPU=/sys/devices/system/cpu/cpufreq/policy0/scaling_governor
GOV_DMC=/sys/devices/platform/dmc/devfreq/dmc/governor
GOV_GPU=
for d in /sys/class/devfreq/*.gpu; do
	[ -e "$d" ] && GOV_GPU="$d/governor" && break
done

SAVED_CPU=
SAVED_DMC=
SAVED_GPU=

save_governors() {
	[ -r "$GOV_CPU" ] && SAVED_CPU=$(cat "$GOV_CPU")
	[ -n "$GOV_DMC" ] && [ -r "$GOV_DMC" ] && SAVED_DMC=$(cat "$GOV_DMC")
	[ -n "$GOV_GPU" ] && [ -r "$GOV_GPU" ] && SAVED_GPU=$(cat "$GOV_GPU")
}

set_governors() {
	local target path want
	for target in "$GOV_CPU:performance" "$GOV_GPU:performance" "$GOV_DMC:performance"; do
		path=${target%%:*}
		want=${target##*:}
		[ -n "$path" ] && [ -w "$path" ] || continue
		grep -qw "$want" "${path%governor}available_governors" 2>/dev/null || continue
		echo "$want" >"$path" 2>/dev/null || true
	done
}

restore_governors() {
	[ -n "$SAVED_CPU" ] && echo "$SAVED_CPU" >"$GOV_CPU" 2>/dev/null
	[ -n "$SAVED_DMC" ] && echo "$SAVED_DMC" >"$GOV_DMC" 2>/dev/null
	[ -n "$SAVED_GPU" ] && echo "$SAVED_GPU" >"$GOV_GPU" 2>/dev/null
	return 0
}

apply_danger_limits() {
	# muOS 的 danger 配置（CPU/GPU 上限、在线核心数）只由 upstream 启动流程
	# 应用；dArkOS 会话没有那段流程，这里进入会话时按配置夹一次上限。
	local cap target cores total n p want
	cap=$(cat "$MUOS/config/danger/cpu_max" 2>/dev/null || true)
	case "$cap" in '' | *[!0-9]*) cap=0 ;; esac
	for p in /sys/devices/system/cpu/cpufreq/policy*/; do
		[ -w "${p}scaling_max_freq" ] || continue
		[ -r "${p}scaling_available_frequencies" ] || continue
		if [ "$cap" -gt 0 ]; then
			target=$(tr ' ' '\n' <"${p}scaling_available_frequencies" |
				awk -v c="$cap" '$1 + 0 > 0 && $1 + 0 <= c + 0 { v = $1 + 0 } END { print v }')
			[ -n "$target" ] || target=$cap
		else
			target=$(cat "${p}cpuinfo_max_freq" 2>/dev/null || true)
		fi
		case "$target" in '' | *[!0-9]*) continue ;; esac
		printf '%s\n' "$target" >"${p}scaling_max_freq" 2>/dev/null || true
	done

	cap=$(cat "$MUOS/config/danger/gpu_max" 2>/dev/null || true)
	case "$cap" in '' | *[!0-9]*) cap=0 ;; esac
	for p in /sys/class/devfreq/*gpu*/; do
		[ -w "${p}max_freq" ] || continue
		[ -r "${p}available_frequencies" ] || continue
		if [ "$cap" -gt 0 ]; then
			target=$(tr ' ' '\n' <"${p}available_frequencies" |
				awk -v c="$cap" '$1 + 0 > 0 && $1 + 0 <= c + 0 { v = $1 + 0 } END { print v }')
			[ -n "$target" ] || target=$cap
		else
			target=$(tr ' ' '\n' <"${p}available_frequencies" |
				awk '$1 + 0 > 0 { v = $1 + 0 } END { print v }')
		fi
		case "$target" in '' | *[!0-9]*) continue ;; esac
		printf '%s\n' "$target" >"${p}max_freq" 2>/dev/null || true
	done

	cores=$(cat "$MUOS/config/danger/online_cores" 2>/dev/null || true)
	case "$cores" in '' | *[!0-9]*) cores=0 ;; esac
	total=0
	for p in /sys/devices/system/cpu/cpu[0-9]*; do
		[ -d "$p" ] && total=$((total + 1))
	done
	[ "$total" -gt 0 ] || return 0
	if [ "$cores" -eq 0 ] || [ "$cores" -gt "$total" ]; then
		cores=$total
	fi
	for p in /sys/devices/system/cpu/cpu[1-9]*; do
		n=${p##*/cpu}
		[ -w "$p/online" ] || continue
		want=0
		[ "$n" -lt "$cores" ] && want=1
		printf '%s\n' "$want" >"$p/online" 2>/dev/null || true
	done
}

ES_SETTINGS=/home/ark/.emulationstation/es_settings.cfg

# 该 ES fork 的 es_settings.cfg 是无根元素的平铺节点，写入时必须保持同样格式
es_setting_upsert() {
	local type=$1 key=$2 value=$3 tmp="$ES_SETTINGS.tmp" last
	mkdir -p "${ES_SETTINGS%/*}" 2>/dev/null || return 0
	[ -s "$ES_SETTINGS" ] || printf '<?xml version="1.0"?>\n' >"$ES_SETTINGS"
	awk -v k="$key" 'index($0, "name=\"" k "\"") { next } { print }' "$ES_SETTINGS" >"$tmp" || return 0
	if grep -q '</config>' "$tmp"; then
		awk -v t="$type" -v k="$key" -v v="$value" '
			/<\/config>/ && !done {
				printf "\t<%s name=\"%s\" value=\"%s\" />\n", t, k, v
				done = 1
			}
			{ print }
		' "$tmp" >"$ES_SETTINGS" || return 0
	else
		{
			cat "$tmp"
			last=$(tail -c 1 "$tmp" | od -An -tu1 | tr -d ' \n')
			[ "$last" = "10" ] || printf '\n'
			printf '<%s name="%s" value="%s" />\n' "$type" "$key" "$value"
		} >"$ES_SETTINGS" || return 0
	fi
	rm -f "$tmp"
	chown ark:ark "$ES_SETTINGS" 2>/dev/null || true
}

sync_joy_to_es() {
	# ES 只在设置项被改动时写 sysfs；这里把会话里 muxdarkos 改过的
	# 摇杆 / 电源灯 / 电池阈值写回 es_settings.cfg，下次 ES 启动时由
	# darkos-hw-apply.sh 里的 darkos-pwr-apply.sh 重放到内核节点
	local dir=/sys/devices/platform/play_joystick gpio=/sys/devices/platform/power-leds/gpio
	local v r g pair

	if [ -d "$dir" ]; then
		v=$(cat "$dir/adc_deadzone" 2>/dev/null || true)
		case "$v" in
		'' | *[!0-9]*) ;;
		*) es_setting_upsert int AdcDeadZone "$v" ;;
		esac
		for pair in swap_ab:ButtonSwapAb swap_xy:ButtonSwapXy linear_triggers:LinearTriggers; do
			v=$(cat "$dir/${pair%%:*}" 2>/dev/null || true)
			case "$v" in
			0) es_setting_upsert bool "${pair##*:}" false ;;
			1) es_setting_upsert bool "${pair##*:}" true ;;
			esac
		done
	fi

	if [ -r "$gpio" ]; then
		r=$(sed -n 's/^red \([01]\)$/\1/p' "$gpio" | head -n 1)
		g=$(sed -n 's/^green \([01]\)$/\1/p' "$gpio" | head -n 1)
		case "$r" in
		0) es_setting_upsert bool PowerLed.Red.on false ;;
		1) es_setting_upsert bool PowerLed.Red.on true ;;
		esac
		case "$g" in
		0) es_setting_upsert bool PowerLed.Green.on false ;;
		1) es_setting_upsert bool PowerLed.Green.on true ;;
		esac
	fi

	for pair in red:Red green:Green; do
		v=$(cat "/sys/class/leds/${pair%%:*}/battery_threshold" 2>/dev/null || true)
		case "$v" in
		'' | *[!0-9]*) continue ;;
		esac
		es_setting_upsert int "PowerLed.${pair##*:}.threshold" "$v"
	done
}

sync_ark_state() {
	# 硬件状态由 dArkOS 的 brightness-watch/ogage 维护；muOS 设置页读的是
	# /opt/muos/config，进入会话时把真实亮度/音量同步过来，避免显示错位。
	local dir=$MUOS/config/settings/general val path ctl
	ctl=$(head -1 "$MUOS/device/config/audio/control" 2>/dev/null)
	[ -n "$ctl" ] || ctl=DAC
	mkdir -p "$dir" 2>/dev/null || return 0

	for path in /sys/class/backlight/*/brightness; do
		[ -r "$path" ] || continue
		val=$(cat "$path" 2>/dev/null)
		case "$val" in
		'' | *[!0-9]*) ;;
		*) printf '%s\n' "$val" >"$dir/brightness" ;;
		esac
		break
	done

	val=$(amixer sget "$ctl" 2>/dev/null | sed -n 's/.*\[\([0-9]\+\)%\].*/\1/p' | head -n 1)
	case "$val" in
	'' | *[!0-9]*) ;;
	*) printf '%s\n' "$val" >"$dir/volume" ;;
	esac
}

sync_bt_board() {
	# dArkOS 的 bluez 只服务 USB 蓝牙适配器（内置无线电无蓝牙），按内核
	# 已注册的 HCI 决定前端是否显示蓝牙入口
	local dir=$MUOS/device/config/board want=0
	[ -d "$dir" ] || return 0
	set -- /sys/class/bluetooth/hci*
	[ -e "$1" ] && want=1
	[ "$(cat "$dir/bluetooth" 2>/dev/null)" = "$want" ] || printf '%s\n' "$want" >"$dir/bluetooth"
}

ensure_audio_sinks() {
	# 前端按 PipeWire sink 列表存取音量；dArkOS 只有 ALSA，这里给前端
	# 提供一个与 DAC 控件同名的单 sink，避免每次读音量都告警并让音量
	# 保存在该 sink 名下。
	local ctl idx
	ctl=$(head -1 "$MUOS/device/config/audio/control" 2>/dev/null)
	[ -n "$ctl" ] || ctl=DAC
	[ -s "$RUN/audio_sinks" ] || printf '%s\n' "$ctl" >"$RUN/audio_sinks"
	[ -s "$RUN/audio_builtin" ] || printf '%s\n' "$ctl" >"$RUN/audio_builtin"
	idx=$(cat "$MUOS/config/settings/general/audiosink" 2>/dev/null)
	case "$idx" in
	'' | *[!0-9]*) idx=0 ;;
	esac
	[ "$idx" -lt 1 ] || printf '0\n' >"$MUOS/config/settings/general/audiosink"

	# dArkOS 没有 muOS 的音频服务就绪握手，前端会等满 10 秒才出画面；
	# ALSA 在这里总是可用，直接标记就绪。
	mkdir -p "$MUOS/device/config/audio" 2>/dev/null
	[ "$(cat "$MUOS/device/config/audio/ready" 2>/dev/null)" = "1" ] ||
		printf '1\n' >"$MUOS/device/config/audio/ready"
}

setup_roms() {
	# muOS 在 <mount>/ROMS 下找系统目录，dArkOS 的系统直接在 /roms
	mkdir -p "$RUN/rom/ROMS"
	mountpoint -q "$RUN/rom/ROMS" || mount --bind /roms "$RUN/rom/ROMS"
}

teardown_roms() {
	mountpoint -q "$RUN/rom/ROMS" && umount "$RUN/rom/ROMS"
	rm -rf "$RUN/rom"
}

setup_storage() {
	# muOS 把网络配置等放在 <storage>/network，dArkOS 上没有 muOS 的
	# 存储绑定，这里给网络配置提供一个持久目录，重启后 profile 仍在
	mkdir -p "$MUOS/storage/network" "$RUN/storage/network" 2>/dev/null
	mountpoint -q "$RUN/storage/network" ||
		mount --bind "$MUOS/storage/network" "$RUN/storage/network"
}

teardown_storage() {
	mountpoint -q "$RUN/storage/network" && umount "$RUN/storage/network"
	return 0
}

stop_ark_services() {
	# 异步游戏会话（azahar-qt/vita3k）的清理逻辑可能拉起 ES 与 ArkOS 守护；
	# 前端重新取 DRM 前必须再停一次，否则两边抢显示会持续闪烁
	systemctl stop emulationstation 2>/dev/null || true
	systemctl stop ogage.service brightness-watch.service killer_daemon.service 2>/dev/null || true
}

SESSION_MARK=$RUN/frontend/session_active

mark_session_active() {
	mkdir -p "$RUN/frontend" 2>/dev/null || return 0
	: >"$SESSION_MARK"
}

# 耳机插孔切换在 muOS 会话内由本脚本维护（ArkOS 守护已停用）
HEADPHONE_PID=
start_headphone() {
	HEADPHONE_PID=
	[ -x "$MUOS/frontend/headphone-watch.sh" ] || return 0
	"$MUOS/frontend/headphone-watch.sh" >>"$LOG" 2>&1 &
	HEADPHONE_PID=$!
}

stop_headphone() {
	[ -n "$HEADPHONE_PID" ] && kill "$HEADPHONE_PID" 2>/dev/null
	wait "$HEADPHONE_PID" 2>/dev/null
	HEADPHONE_PID=
	return 0
}

BATTERY_PID=
start_battery() {
	BATTERY_PID=
	[ -x "$MUOS/frontend/daemon/mubattery" ] || return 0
	"$MUOS/frontend/daemon/mubattery" >>"$LOG" 2>&1 &
	BATTERY_PID=$!
}

stop_battery() {
	[ -n "$BATTERY_PID" ] && kill "$BATTERY_PID" 2>/dev/null
	wait "$BATTERY_PID" 2>/dev/null
	BATTERY_PID=
	return 0
}

# 组合键（L2+R2+START）由 muhotkey 监听并调用 exit.sh 让前端退出
HOTKEY_PID=
start_hotkey() {
	HOTKEY_PID=
	[ -x "$MUOS/frontend/daemon/muhotkey" ] || return 0
	"$MUOS/frontend/daemon/muhotkey" >>"$LOG" 2>&1 &
	HOTKEY_PID=$!
}

stop_hotkey() {
	[ -n "$HOTKEY_PID" ] && kill "$HOTKEY_PID" 2>/dev/null
	wait "$HOTKEY_PID" 2>/dev/null
	HOTKEY_PID=
	return 0
}

start_es_fallback() {
	# 系统正在关机/重启时不能拉起 ES，否则会拖住关机
	case "$(systemctl is-system-running 2>/dev/null)" in
	stopping | offline | maintenance) return 0 ;;
	esac
	# 本单元正在退出，直接 systemctl start 会被 systemd 当作与自身
	# Conflicts 冲突而取消剩余任务；放进独立瞬态单元里延后执行。
	systemd-run --no-block --collect --unit="muos-es-fallback-$$" \
		/bin/sh -c 'sleep 1; systemctl --no-block start emulationstation.service; systemctl --no-block start brightness-watch.service ogage.service killer_daemon.service' \
		>/dev/null 2>&1 ||
		systemctl --no-block start emulationstation.service >/dev/null 2>&1 || true
}

service_restart_pending() {
	# systemctl restart 时 stop 阶段会触发 SIGTERM；若此时回退并启动 ES，
	# 会和新单元因 Conflicts 互相取消启动任务，所以必须识别出重启。
	systemctl list-jobs --no-legend 2>/dev/null |
		awk '$2 == "muos-frontend.service" && ($3 == "start" || $3 == "restart") { found = 1 } END { exit found ? 0 : 1 }'
}

on_term() {
	# 摇杆校准（muos-ogage 瞬态单元）会先停掉本单元再占用 tty1，此时不能回退到 ES
	if [ "$SERVICE_MODE" = 1 ] && ! service_restart_pending &&
		! systemctl is-active --quiet muos-ogage.service; then
		case "$(systemctl is-system-running 2>/dev/null)" in
		stopping | offline | maintenance) ;;
		*) FALLBACK_ES=1 ;;
		esac
	fi
	exit 0
}

finish() {
	stop_hotkey
	stop_headphone
	stop_battery
	teardown_roms
	teardown_storage
	restore_governors
	sync_joy_to_es
	rm -f "$SESSION_MARK" "$RUN/input_resume"
	if [ "$SERVICE_MODE" = 1 ]; then
		# 服务模式：ES/ogage/killer_daemon 不归本会话管理，仅在回退时拉起 ES
		[ "$FALLBACK_ES" = 1 ] && start_es_fallback
	else
		systemctl restart killer_daemon.service >/dev/null 2>&1 || true
		systemctl restart ogage.service >/dev/null 2>&1 || true
		systemctl start emulationstation
	fi
}
trap finish EXIT
trap on_term INT TERM

if [ ! -x "$FRONTEND" ]; then
	echo "muos: $FRONTEND is missing" >&2
	if [ "$SERVICE_MODE" = 1 ]; then
		# 正常退出以免 systemd 反复重启；finish 里会回退到 ES
		FALLBACK_ES=1
		exit 0
	fi
	exit 1
fi

mark_session_active
# ArkOS 的热键/背光守护与 muOS 抢输入，会话期间必须停掉；开机时也可能
# 被 dArkOS 的 @reboot cron 先拉起来
stop_ark_services
sleep 1

save_governors
set_governors
apply_danger_limits
mkdir -p "$RUN/log" "$RUN/storage"
setup_roms
setup_storage
sync_ark_state
sync_bt_board
ensure_audio_sinks
start_headphone
start_battery

# 上一次会话异常结束时可能留下退出标记，先清掉再启动
rm -f "$RUN/safe_quit" "$RUN/action"

# muOS 的正常启动流程会清 reset 标记；dArkOS 上缺了这段，导致每次开机
# 误弹“意外断电/勿用 reset”提示
printf '1' >/tmp/done_reset 2>/dev/null
printf '0' >"$MUOS/config/system/used_reset" 2>/dev/null

FAST_EXITS=0

while :; do
	start_hotkey
	LOOP_START=$(date +%s)
	"$FRONTEND" >>"$LOG" 2>&1
	stop_hotkey

	ACTION=$(sed -n 1p "$RUN/action" 2>/dev/null || true)
	rm -f "$RUN/action" "$RUN/safe_quit"
	printf '%s muos-session: action=%s\n' "$(date '+%F %T')" "${ACTION:-none}" >>"$LOG"

	if [ -s "$RUN/content" ]; then
		"$LAUNCH" "$RUN/content" >>"$LOG" 2>&1
		rm -f "$RUN/content" "$RUN/controller" "$RUN/governor" "$RUN/retroarch" \
			"$RUN/filter" "$RUN/shader" "$RUN/overlay_options" "$RUN/splash"
		# 游戏结束后回到打开游戏时的模块（muxplore 靠 EXPLORE_DIR 记住目录）
		case "${ACTION:-}" in
		explore | collection | history)
			printf '%s\n' "$ACTION" >"$RUN/action"
			;;
		esac
		# 兜底：异步会话若仍拉起了 ES/ArkOS 守护，前端取 DRM 前再停一次
		stop_ark_services
		sleep 1
		continue
	fi

	case "${ACTION:-}" in
	shutdown)
		stop_hotkey
		stop_headphone
		stop_battery
		teardown_roms
		teardown_storage
		restore_governors
		sync_joy_to_es
		rm -f "$SESSION_MARK"
		trap - EXIT
		# --no-block：关机事务会停掉本单元，阻塞等待会被自己拖住
		systemctl --no-block poweroff
		exit 0
		;;
	reboot)
		stop_hotkey
		stop_headphone
		stop_battery
		teardown_roms
		teardown_storage
		restore_governors
		sync_joy_to_es
		rm -f "$SESSION_MARK"
		trap - EXIT
		systemctl --no-block reboot
		exit 0
		;;
	exit)
		# 服务模式下退出热键/手动停止回到 ES
		if [ "$SERVICE_MODE" = 1 ]; then
			FALLBACK_ES=1
		fi
		break
		;;
	terminal)
		# module_app 通过 safe_quit 跳出前端，终端在 wrapper 里、前端进程外运行
		"$MUOS/frontend/module/muxterm" >>"$LOG" 2>&1
		printf 'app\n' >"$RUN/action"
		continue
		;;
	app)
		APP=$(sed -n 1p "$RUN/application" 2>/dev/null || true)
		rm -f "$RUN/application"
		if [ -n "$APP" ] && [ -x "$APP/mux_launch.sh" ]; then
			"$APP/mux_launch.sh" "$APP" >>"$LOG" 2>&1
		fi
		printf 'app\n' >"$RUN/action"
		continue
		;;
	credits)
		"$MUOS/frontend/module/mucredits" >>"$LOG" 2>&1
		printf 'launcher\n' >"$RUN/action"
		continue
		;;
	esac

	# 其余 action（launcher/explore/主题刷新等）继续交给下一轮前端
	if [ $(($(date +%s) - LOOP_START)) -lt 10 ]; then
		FAST_EXITS=$((FAST_EXITS + 1))
	else
		FAST_EXITS=0
	fi
	if [ "$FAST_EXITS" -ge 5 ]; then
		printf '%s muos-session: frontend keeps quitting (action=%s), returning to ES\n' \
			"$(date '+%F %T')" "${ACTION:-none}" >>"$LOG"
		FALLBACK_ES=1
		break
	fi
	printf '%s\n' "${ACTION:-launcher}" >"$RUN/action"
done