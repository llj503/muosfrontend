#!/bin/bash
# Run the joystick calibration tool on the console, then restore the frontend.
systemctl stop muos-frontend
sleep 2
setsid sh -c 'exec /usr/local/bin/ogage </dev/tty1 >/dev/tty1 2>&1' &
CHILD=$!
wait "$CHILD"
systemctl start muos-frontend