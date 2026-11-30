#!/bin/sh
# dArkOS 上以 NetworkManager 实现 muOS 的 S02network 接口。
# 前端只依赖这些动作与 /run/muos/network/<profile>.status 状态文件；
# 链路管理交给 NM，断开/连接不触碰 wpa_supplicant 或内核模块。
set -u

MUOS=/opt/muos
RUN=/run/muos
CFG=$MUOS/config/network
PROF_DIR=$RUN/storage/network
STATUS_DIR=$RUN/network
CONNECTING=$RUN/network_connecting

IFACE=$(sed -n 1p "$MUOS/device/config/network/iface_active" 2>/dev/null)
[ -n "$IFACE" ] || IFACE=$(sed -n 1p "$MUOS/device/config/network/iface" 2>/dev/null)
[ -n "$IFACE" ] || IFACE=wlan0

RC_OK=0
RC_FAIL=1
RC_INVALID_PASSWORD=2
RC_AP_NOT_FOUND=3
RC_AUTH_TIMEOUT=4
RC_DHCP_FAILED=5
RC_LINK_TIMEOUT=6
RC_WPA_START_FAILED=7

CURRENT_PROFILE=""
CONN_NAME=""

get() {
	[ -f "$CFG/$1" ] && sed -n 1p "$CFG/$1" 2>/dev/null
}

put() {
	printf '%s\n' "$2" >"$CFG/$1" 2>/dev/null
}

ini_get() {
	[ -f "$1" ] || return 1
	awk -F= -v k="$2" '
		/^\[/ { next }
		$1 == k { sub(/^[^=]*=/, ""); print; exit }
	' "$1"
}

SET_STATUS() {
	[ -n "$CURRENT_PROFILE" ] || return 0
	mkdir -p "$STATUS_DIR" 2>/dev/null
	printf '%s' "$1" >"$STATUS_DIR/$CURRENT_PROFILE.status"
}

CLEAR_STATUS() {
	[ -n "$CURRENT_PROFILE" ] && rm -f "$STATUS_DIR/$CURRENT_PROFILE.status"
}

FAIL_WITH() {
	SET_STATUS "$1"
	sleep 2
	CLEAR_STATUS
	return "$2"
}

nm_state() {
	nmcli -g GENERAL.STATE device show "$IFACE" 2>/dev/null | sed -n 1p
}

nm_connected() {
	case "$(nm_state)" in
	100*) return 0 ;;
	esac
	return 1
}

nm_active_con() {
	nmcli -g GENERAL.CONNECTION device show "$IFACE" 2>/dev/null | sed -n 1p
}

nm_active_ssid() {
	CON=$(nm_active_con)
	[ -n "$CON" ] && [ "$CON" != "--" ] || return 1
	SSID=$(nmcli -g 802-11-wireless.ssid connection show "$CON" 2>/dev/null | sed -n 1p)
	[ -n "$SSID" ] || return 1
	printf '%s\n' "$SSID"
}

nm_ip() {
	ADDR=$(nmcli -g IP4.ADDRESS device show "$IFACE" 2>/dev/null | sed -n 1p)
	[ -n "$ADDR" ] || return 1
	printf '%s\n' "${ADDR%%/*}"
}

con_exists() {
	nmcli -t -f NAME connection show 2>/dev/null | grep -Fxq "$1"
}

MASK_TO_CIDR() {
	MASK="$1"
	case "$MASK" in
	'')
		printf '24\n'
		return 0
		;;
	esac
	CIDR=0
	IFS=.
	for OCT in $MASK; do
		case "$OCT" in
		255) CIDR=$((CIDR + 8)) ;;
		254) CIDR=$((CIDR + 7)) ;;
		252) CIDR=$((CIDR + 6)) ;;
		248) CIDR=$((CIDR + 5)) ;;
		240) CIDR=$((CIDR + 4)) ;;
		224) CIDR=$((CIDR + 3)) ;;
		192) CIDR=$((CIDR + 2)) ;;
		128) CIDR=$((CIDR + 1)) ;;
		*) ;;
		esac
	done
	unset IFS
	printf '%s\n' "$CIDR"
}

FIND_PROFILE_NAME() {
	SSID="$1"
	NAME=$(get profile_name)
	if [ -n "$NAME" ] && [ -f "$PROF_DIR/$NAME.ini" ]; then
		printf '%s\n' "$NAME"
		return 0
	fi
	for f in "$PROF_DIR"/*.ini; do
		[ -f "$f" ] || continue
		[ "$(ini_get "$f" ssid)" = "$SSID" ] || continue
		BASE=${f##*/}
		printf '%s\n' "${BASE%.ini}"
		return 0
	done
	printf '%s\n' "$SSID"
}

LOAD_PROFILE() {
	FILE="$PROF_DIR/$1.ini"
	[ -f "$FILE" ] || return 1

	put ssid "$(ini_get "$FILE" ssid)"
	put pass "$(ini_get "$FILE" pass)"
	put type "$(ini_get "$FILE" type)"
	put address "$(ini_get "$FILE" address)"
	put subnet "$(ini_get "$FILE" subnet)"
	put gateway "$(ini_get "$FILE" gateway)"
	put dns "$(ini_get "$FILE" dns)"
	put profile_name "$1"
	return 0
}

SYNC_AUTOCONNECT() {
	for f in "$PROF_DIR"/*.ini; do
		[ -f "$f" ] || continue
		BASE=${f##*/}
		NAME=${BASE%.ini}
		SSID=$(ini_get "$f" ssid)
		[ -n "$SSID" ] || continue
		con_exists "$SSID" || continue
		AUTO=$(ini_get "$f" autoconnect)
		[ "$AUTO" = 0 ] && WANT=no || WANT=yes
		nmcli connection modify "$SSID" connection.autoconnect "$WANT" 2>/dev/null
	done
}

ENSURE_CONNECTION() {
	SSID="$1"
	PSK="$2"
	TYPE="$3"

	if con_exists "$SSID"; then
		CONN_NAME="$SSID"
	else
		if [ -n "$PSK" ]; then
			nmcli connection add type wifi con-name "$SSID" ssid "$SSID" \
				connection.autoconnect yes wifi-sec.key-mgmt wpa-psk >/dev/null 2>&1 || return 1
		else
			nmcli connection add type wifi con-name "$SSID" ssid "$SSID" \
				connection.autoconnect yes wifi-sec.key-mgmt none >/dev/null 2>&1 || return 1
		fi
		CONN_NAME="$SSID"
	fi

	if [ -n "$PSK" ]; then
		nmcli connection modify "$CONN_NAME" wifi-sec.key-mgmt wpa-psk wifi-sec.psk "$PSK" 2>/dev/null
	else
		nmcli connection modify "$CONN_NAME" wifi-sec.key-mgmt none 2>/dev/null
	fi

	if [ "$TYPE" = static ]; then
		ADDR=$(get address)
		SUB=$(get subnet)
		GW=$(get gateway)
		DNSA=$(get dns)
		CIDR=$(MASK_TO_CIDR "$SUB")
		nmcli connection modify "$CONN_NAME" ipv4.method manual \
			ipv4.addresses "$ADDR/$CIDR" 2>/dev/null
		if [ -n "$GW" ]; then
			nmcli connection modify "$CONN_NAME" ipv4.gateway "$GW" 2>/dev/null
		else
			nmcli connection modify "$CONN_NAME" ipv4.gateway "" 2>/dev/null
		fi
		if [ -n "$DNSA" ]; then
			nmcli connection modify "$CONN_NAME" ipv4.dns "$DNSA" 2>/dev/null
		else
			nmcli connection modify "$CONN_NAME" ipv4.dns "" 2>/dev/null
		fi
	else
		nmcli connection modify "$CONN_NAME" ipv4.method auto \
			ipv4.addresses "" ipv4.gateway "" ipv4.dns "" 2>/dev/null
	fi

	return 0
}

UP_CONNECTION() {
	OUT=$(nmcli --wait 35 connection up "$1" 2>&1)
	RC=$?
	[ "$RC" -eq 0 ] && return 0

	case "$OUT" in
	*"secrets"* | *"password"* | *"802-11-wireless-security.psk"*)
		return "$RC_INVALID_PASSWORD"
		;;
	*"No network with SSID"* | *"not found"* | *"No suitable device"*)
		return "$RC_AP_NOT_FOUND"
		;;
	*"timed out"* | *"timeout"*)
		return "$RC_AUTH_TIMEOUT"
		;;
	esac
	return "$RC_FAIL"
}

DO_CONNECT() {
	MODE="${1:-start}" # start | connect
	NAME="${2:-}"

	if [ "$MODE" = connect ] && [ -n "$NAME" ]; then
		if ! LOAD_PROFILE "$NAME"; then
			printf 'muos-net: profile not found: %s\n' "$NAME" >&2
			return "$RC_FAIL"
		fi
		CURRENT_PROFILE="$NAME"
	elif [ -n "$(get ssid)" ]; then
		CURRENT_PROFILE=$(FIND_PROFILE_NAME "$(get ssid)")
	else
		CURRENT_PROFILE=""
	fi

	: >"$CONNECTING"
	SET_STATUS ASSOCIATING

	SSID=$(get ssid)
	PSK=$(get pass)
	TYPE=$(get type)
	case "$TYPE" in
	1 | static | STATIC) TYPE=static ;;
	*) TYPE=dhcp ;;
	esac

	if [ -n "$SSID" ]; then
		mkdir -p "$PROF_DIR" 2>/dev/null
		if ! ENSURE_CONNECTION "$SSID" "$PSK" "$TYPE"; then
			rm -f "$CONNECTING"
			CLEAR_STATUS
			return "$RC_WPA_START_FAILED"
		fi
		SET_STATUS WAITING_IP
		# 已连在同一 SSID 上时只重放配置，避免整段断线
		if nm_connected && [ "$(nm_active_ssid 2>/dev/null)" = "$SSID" ]; then
			nmcli device reapply "$IFACE" >/dev/null 2>&1 || UP_CONNECTION "$CONN_NAME"
		else
			UP_CONNECTION "$CONN_NAME"
		fi
		RC=$?
		if [ "$RC" -ne 0 ]; then
			rm -f "$CONNECTING"
			CLEAR_STATUS
			put active ""
			return "$RC"
		fi
	else
		# 没有指定 SSID：让 NM 用已有连接自动接入
		SET_STATUS WAITING_IP
		if ! nmcli --wait 35 device connect "$IFACE" >/dev/null 2>&1; then
			rm -f "$CONNECTING"
			FAIL_WITH FAILED "$RC_FAIL"
			rm -f "$CONNECTING"
			return "$RC_FAIL"
		fi
		SSID=$(nm_active_ssid) || SSID=""
		[ -n "$SSID" ] && CURRENT_PROFILE=$(FIND_PROFILE_NAME "$SSID")
	fi

	IP=""
	TRIES=0
	while [ "$TRIES" -lt 15 ]; do
		IP=$(nm_ip) && break
		sleep 1
		TRIES=$((TRIES + 1))
	done

	if [ -z "$IP" ]; then
		rm -f "$CONNECTING"
		FAIL_WITH DHCP_FAILED "$RC_DHCP_FAILED"
		rm -f "$CONNECTING"
		return "$RC_DHCP_FAILED"
	fi

	put address "$IP"
	[ -n "$CURRENT_PROFILE" ] && put active "$CURRENT_PROFILE"
	[ -n "$CURRENT_PROFILE" ] && set_ssid "$(get ssid)"
	SYNC_AUTOCONNECT
	SET_STATUS CONNECTED
	rm -f "$CONNECTING"
	return "$RC_OK"
}

set_ssid() {
	# 自动接入时把实际 SSID 回写给配置，前端保存流程依赖该值
	[ -n "$1" ] && put ssid "$1"
}

DO_DISCONNECT() {
	nmcli device disconnect "$IFACE" >/dev/null 2>&1
	NAME=$(get active)
	[ -n "$NAME" ] && rm -f "$STATUS_DIR/$NAME.status"
	put active ""
	rm -f "$CONNECTING"
	return 0
}

DO_STATUS() {
	ACTIVE_PROFILE=$(get active)
	CURRENT_STATUS=""
	[ -n "$ACTIVE_PROFILE" ] && [ -f "$STATUS_DIR/$ACTIVE_PROFILE.status" ] &&
		IFS= read -r CURRENT_STATUS <"$STATUS_DIR/$ACTIVE_PROFILE.status"
	# 导入的凭据没走过 connect 流程时没有状态文件，按链路实况报告
	if [ -z "$CURRENT_STATUS" ] && [ -n "$ACTIVE_PROFILE" ] && nm_connected; then
		CURRENT_STATUS=CONNECTED
	fi

	IP=$(nm_ip 2>/dev/null || true)
	IFACE_UP=0
	[ -d "/sys/class/net/$IFACE" ] && IFACE_UP=1
	WPA_STATE=0
	nm_connected && WPA_STATE=1

	printf "Interface:\t%s\t(%s)\n" "$IFACE" "$([ "$IFACE_UP" -eq 1 ] && printf "up" || printf "down")"
	printf "Module:\t\t%s\t(%s)\n" "nmcli" "$([ "$WPA_STATE" -eq 1 ] && printf "loaded" || printf "not loaded")"
	printf "WPA Supplicant:\t%s\n" "$([ "$WPA_STATE" -eq 1 ] && printf "running" || printf "stopped")"
	printf "Active Profile:\t%s\n" "${ACTIVE_PROFILE:-none}"
	printf "IP Address:\t%s\n" "${IP:-none}"
	printf "Status:\t\t%s\n" "${CURRENT_STATUS:-inactive}"

	[ -n "$IP" ] && return 0
	return 1
}

case "${1:-start}" in
start)
	DO_CONNECT start
	;;
connect)
	DO_CONNECT connect "${2:-}"
	;;
restart)
	NAME=$(get active)
	[ -n "$NAME" ] && rm -f "$STATUS_DIR/$NAME.status"
	put active ""
	DO_CONNECT start
	;;
disconnect)
	DO_DISCONNECT session
	;;
stop)
	DO_DISCONNECT full
	;;
load | unload)
	exit 0
	;;
status)
	DO_STATUS
	;;
*)
	printf 'Usage: %s {start|connect <profile>|stop|disconnect|restart|load|unload|status}\n' "$0" >&2
	exit 1
	;;
esac
