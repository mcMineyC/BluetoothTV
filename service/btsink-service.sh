#!/bin/sh
# Started by launchd (com.bluetoothtv.btsink, S8). Runs btsink in service mode in place of Apple's BTServer.
B=/var/mobile/bt
cd $B || exit 1

# BTServer must not hold the UART. It is disabled with launchctl unload -w; this covers a manual reload.
launchctl unload /System/Library/LaunchDaemons/com.apple.BTServer.plist 2>/dev/null
killall BTServer BlueTool 2>/dev/null

# Keep the last log; launchd appends to btsink.log.
if [ -f btsink.log ] && [ "$(wc -c < btsink.log)" -gt 2000000 ]; then mv -f btsink.log btsink.log.1; fi
echo "== $(date) btsink-service start"

export BTSINK_NAME="${BTSINK_NAME:-Apple TV (BT sink)}" BTSINK_SCAN=0 BTSINK_HCIDUMP=0

# After a cold boot the chip is not booted (normally BTServer's job): seen 2026-12-21, HCI_Reset unanswered
# until "BlueTool -F boot" ran. btsink creates /tmp/btsink-chip-ok once HCI is up, and exits after 20 s if
# it never comes up. So BlueTool runs on the first start of a boot and after any start that never got HCI up;
# a restart while the chip is up (crash, reinstall) skips it.
# /tmp is not guaranteed to be cleared at boot: drop the markers when the boot time changed.
BOOT=$(sysctl -n kern.boottime | sed 's/.*sec = \([0-9]*\).*/\1/')
if [ "$(cat $B/.boottime 2>/dev/null)" != "$BOOT" ]; then
  rm -f /tmp/btsink-tried /tmp/btsink-chip-ok
  echo "$BOOT" > $B/.boottime
fi
if [ ! -e /tmp/btsink-chip-ok ] && [ -x /usr/sbin/BlueTool ]; then
  echo "== chip not up yet this boot: BlueTool -F boot"
  /usr/sbin/BlueTool -F boot 2>&1 | tail -5
fi
touch /tmp/btsink-tried

exec $B/btsink 0
