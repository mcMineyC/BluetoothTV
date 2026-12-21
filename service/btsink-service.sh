#!/bin/sh
# Started by launchd (com.bluetoothtv.btsink, S8). Runs btsink in service mode in place of Apple's BTServer.
B=/var/mobile/bt
cd $B || exit 1

# BTServer (and its BlueTool helper) must not hold the UART. It is disabled with launchctl disable; this covers
# a manual reload.
launchctl unload /System/Library/LaunchDaemons/com.apple.BTServer.plist 2>/dev/null
killall BTServer BlueTool 2>/dev/null

# Keep the last log; launchd appends to btsink.log.
if [ -f btsink.log ] && [ "$(wc -c < btsink.log)" -gt 2000000 ]; then mv -f btsink.log btsink.log.1; fi
echo "== $(date) btsink-service start"

export BTSINK_NAME="${BTSINK_NAME:-Apple TV (BT sink)}" BTSINK_SCAN=0 BTSINK_HCIDUMP=0

# btsink power-cycles the chip and loads its firmware itself (btsink/chip_boot.c). The firmware is
# firmware.hcd, saved by "btsink extract-fw" at install; without it btsink reads /usr/sbin/BlueTool.

exec $B/btsink 0
