#!/bin/bash
# Switch the ROM library between the main SD (SD1) and the second SD slot (SD2).
set -u
MODE=${1:-sd1}
ES=/etc/emulationstation

find_sd2() {
    root=$(findmnt -no SOURCE / 2>/dev/null)
    root=${root#/dev/}
    root=${root%%p[0-9]*}
    for d in /sys/block/mmcblk*; do
        [ -e "$d" ] || continue
        n=${d##*/}
        [ "$n" = "$root" ] && continue
        case "$n" in *boot*) continue ;; esac
        [ "$(cat "$d/device/type" 2>/dev/null)" = "SD" ] || continue
        if [ -b "/dev/${n}p1" ]; then
            echo "/dev/${n}p1"
        else
            echo "/dev/$n"
        fi
        return 0
    done
    return 1
}

case "$MODE" in
    sd2)
        DEV=$(find_sd2) || exit 2
        mkdir -p /roms2
        FSTYPE=$(lsblk -no FSTYPE "$DEV")
        if [ "$FSTYPE" = "ext4" ]; then
            mount -t ext4 "$DEV" /roms2 || exit 3
        else
            mount -t "$FSTYPE" -o umask=0000,iocharset=utf8,uid=1000,gid=1000 "$DEV" /roms2 || exit 3
        fi
        mount --bind /roms2 /roms
        mount --bind /roms2 /run/muos/rom/ROMS
        grep -q " $DEV /roms2 " /etc/fstab || \
            echo "$DEV /roms2 $FSTYPE defaults,umask=000,uid=1000,gid=1000,noatime 0 0" >> /etc/fstab
        [ -f "$ES/es_systems.cfg.sd2" ] && cp -f "$ES/es_systems.cfg.sd2" "$ES/es_systems.cfg"
        ;;
    sd1)
        umount /roms 2>/dev/null
        umount /roms2 2>/dev/null
        mount /roms
        mount --bind /roms /run/muos/rom/ROMS
        sed -i '\# /roms2 #d' /etc/fstab
        [ -f "$ES/es_systems.cfg.sd1" ] && cp -f "$ES/es_systems.cfg.sd1" "$ES/es_systems.cfg"
        ;;
    *)
        exit 1
        ;;
esac