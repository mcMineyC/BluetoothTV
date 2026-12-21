#!/usr/bin/env bash
# BluetoothTV driver: recon + firmware extraction for the Apple TV 3 (BCM4334).
#
#   bash bt.sh <step> [...]
#
#   ping      check ssh, print uname/id
#   verify    compare local BlueTool/BTServer against the box (size, md5 if present)
#   backup    copy BT launchd plists, BT binaries, MobileBluetooth dir -> out/backup/
#   recon     read-only probes (tools, logs, sysctl, audio frameworks) -> out/recon/
#   recon2    more probes: /etc/bluetool, otool imports, uart strings -> out/recon/2*.txt
#   disasm    otool disassembly of local binaries + callers of socket/connect/ioctl -> out/*.s
#   probe     build tools/probe_ctl.c with the JellyfinTV toolchain, push, run (connect-only)
#   hci       UNLOADS BTServer (left unloaded), runs hci_probe (3 Mbaud termios + /dev/btwake +
#             6 read-only HCI commands). Asks for confirmation (HCI_YES=1 skips).
#   bluetool  same unload; drives Apple's own BlueTool CLI (device/hci info/wake) as a reference,
#             compares with hci_probe. BT_BOOT=1 also runs `BlueTool -F boot`. Asks for confirmation.
#   trace     same unload; runs BlueTool with tools/trace.c injected (DYLD_INSERT_LIBRARIES) to log
#             every open/ioctl/setsockopt/read/write it does. Asks for confirmation.
#   link      same unload; runs hci_probe with no confirmation prompt.
#   extract   offline analysis of local BlueTool/BTServer -> out/ (HCD blobs, strings)
#   btstack-fetch  clone BTstack (pinned) into vendor/btstack
#   btsink-build   cross-compile btsink (BTstack + btsink/*.c) -> out/bin/btsink
#   btsink    UNLOADS BTServer (left unloaded); runs btsink: discoverable + inquiry scan (S2).
#             env BTSINK_SECS (60; 600 with UNTIL_REQUEST), BTSINK_NAME, BTSINK_SCAN=0|1, BTSINK_HCIDUMP=1,
#             BTSINK_UNTIL_REQUEST=1 (passive, wait for an incoming connection request, exit 30 s after),
#             BTSINK_PAIR=aa:bb:cc:dd:ee:ff (S4: WE initiate pairing with that device, then exit),
#             BTSINK_FORGET=1 (delete stored link keys first). Keys: /var/mobile/bt/btsink_<bdaddr>.tlv. -> out/recon/40-btsink.txt
#   tone [secs] [hz]  S7a: AudioQueue sine on the box, no BT (TONE_SESSION=0 skips AudioSession) -> out/recon/50-tone.txt
#   btsink-start / btsink-stop / btsink-log   service mode in the background (no time limit), SIGTERM stop, log tail
#             + /var/mobile/bt/nowplaying.json. Commands: echo play|pause|toggle|next|prev|vol N > /var/mobile/bt/btsink.cmd
#   stty      read UART termios (opt-in: first step that opens the BT UART)
#   all       ping verify backup recon extract   (NOT stty)
#
# Each stage that completes successfully is committed (the repo tracks ALL files, no ignores):
#   git add . && git commit -m "Stage <name> Complete"   (see commit_stage below).
#
# Env: ATV_IP (default 192.168.1.67), ATV_PASSWORD (default alpine), PYTHON,
#      JFTV (JellyfinTV checkout with vendor/sdk, default ~/Developer/JellyfinTV).
# Stages hci, bluetool, trace and link UNLOAD com.apple.BTServer and NEVER reload it; each prints the
# reload command when it finishes. hci_probe sends read-only HCI commands to the BT UART. Everything
# else is read-only on the box apart from pushing tools to /var/mobile/bt/.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
IP="${ATV_IP:-192.168.1.67}"
ATV_SH="${ATV_SH:-$HERE/tools/atv.sh}"
OUT="$HERE/out"
BLUETOOL="${BLUETOOL:-$HERE/BlueTool}"
BTSERVER="${BTSERVER:-$HERE/BTServer}"
PY="${PYTHON:-python3}"
JFTV="${JFTV:-$HOME/Developer/JellyfinTV}"
SDK="$JFTV/vendor/sdk/iPhoneOS9.3.sdk"

run() { sh "$ATV_SH" "$IP" "$@"; }
say() { printf '==> %s\n' "$*" >&2; }

BT_PLIST=/System/Library/LaunchDaemons/com.apple.BTServer.plist
# Stages that unload BTServer never reload it. They end by printing how to.
reload_hint() {
  say "BTServer is left UNLOADED (no stage reloads it). To reload Apple's BT stack:"
  say "  sh $ATV_SH $IP 'launchctl load $BT_PLIST'"
}

# run with a watchdog: run_t <seconds> <cmd>
run_t() {
  local t="$1"; shift
  run "$@" &
  local p=$!
  ( sleep "$t"; pkill -P "$p" 2>/dev/null; kill "$p" 2>/dev/null ) &
  local w=$!
  wait "$p" 2>/dev/null
  local rc=$?
  kill "$w" 2>/dev/null
  return "$rc"
}

# pull <remote> <local>: binary-safe copy via ssh cat, size-verified
pull() {
  mkdir -p "$(dirname "$2")"
  if ! run "cat '$1'" > "$2" 2>"$2.err"; then say "FAIL  $1 ($(head -c 200 "$2.err"))"; return 1; fi
  [ -s "$2.err" ] || rm -f "$2.err"
  local rsz lsz
  rsz="$(run "wc -c < '$1'" 2>/dev/null | tr -d ' \r\n')"
  lsz="$(wc -c < "$2" | tr -d ' ')"
  if [ "$rsz" = "$lsz" ]; then say "ok    $1 ($lsz bytes)"; else say "SIZE MISMATCH $1 remote=$rsz local=$lsz"; return 1; fi
}

cmd_ping() {
  say "ping $IP"
  run 'uname -a; id' || { say "ssh failed (box asleep? wrong IP? sshd up?)"; return 1; }
}

cmd_verify() {
  local f
  for f in BlueTool BTServer; do
    local local_f="$HERE/$f"
    [ -f "$local_f" ] || { say "missing local $local_f"; continue; }
    local rsz lsz rmd lmd
    rsz="$(run "wc -c < /usr/sbin/$f" | tr -d ' \r\n')"
    lsz="$(wc -c < "$local_f" | tr -d ' ')"
    rmd="$(run "md5 -q /usr/sbin/$f 2>/dev/null || md5sum /usr/sbin/$f 2>/dev/null" | awk '{print $1}' | tr -d '\r')"
    lmd="$(md5 -q "$local_f" 2>/dev/null || md5sum "$local_f" | awk '{print $1}')"
    printf '%-10s size remote=%s local=%s' "$f" "$rsz" "$lsz"
    if [ -n "$rmd" ]; then printf '  md5 remote=%s local=%s' "$rmd" "$lmd"; fi
    if [ "$rsz" = "$lsz" ] && { [ -z "$rmd" ] || [ "$rmd" = "$lmd" ]; }; then echo '  MATCH'; else echo '  DIFFERENT'; fi
  done
}

cmd_backup() {
  local B="$OUT/backup" f
  say "backup -> $B"
  for f in $(run 'ls /System/Library/LaunchDaemons/com.apple.B*.plist' | tr -d '\r'); do pull "$f" "$B$f"; done
  for f in BlueTool BTServer BTAvrcp BTLEServer BTMap BTPbap; do pull "/usr/sbin/$f" "$B/usr/sbin/$f"; done
  for f in $(run 'ls /private/var/mobile/Library/MobileBluetooth/* /private/var/mobile/Library/Preferences/*luetooth* 2>/dev/null' | tr -d '\r'); do
    pull "$f" "$B$f"
  done
}

r() { # r <name> <remote command>
  mkdir -p "$OUT/recon"
  say "recon $1"
  { echo "# $2"; run "$2" 2>&1; } > "$OUT/recon/$1.txt"
}

cmd_recon() {
  r 01-system     'uname -a; sysctl hw.machine hw.model kern.osversion kern.version 2>&1; cat /System/Library/CoreServices/SystemVersion.plist 2>&1 | head -c 3000'
  r 02-launchd    'launchctl list 2>&1 | grep -i -E "blue|bt|audio|media|airplay"'
  r 03-ps         'ps aux 2>&1 | grep -i -E "blue|BT|mediaserver|coreaudio|AppleTV|airplay" | grep -v grep'
  r 04-dev        'ls -la /dev | grep -i -E "blue|bt|uart|aes"'
  r 05-bins       'ls -la /usr/sbin /usr/bin /bin /sbin /usr/local/bin 2>/dev/null | grep -i -E "lsof|ioreg|nvram|plutil|otool|gdb|lldb|stty|strings|clang|gcc|tar |python|killall|debugserver|cycript|sysctl|dmesg|syslog|gestalt|launchctl|ldid|jtool|xxd|hexdump|od "'
  r 06-uart-owner 'lsof 2>&1 | grep -i -E "bluetooth|uart" | head -20'
  r 07-logs       'dmesg 2>&1 | grep -i -E "bluetooth|bt|hci|uart|bcm" | tail -100; echo ---; ls -la /private/var/log /private/var/mobile/Library/Logs /private/var/mobile/Library/Logs/Bluetooth 2>&1'
  r 08-syslog     'syslog 2>&1 | grep -i -E "bluetool|btserver|\.hcd|bluetooth|hci" | tail -150'
  r 09-hw-config  'nvram -p 2>&1 | head -60; echo ---; sysctl -a 2>&1 | grep -i -E "bluetooth|wifi|module|board|chip|hw\." | head -60'
  r 10-bt-files   'ls -laR /private/var/mobile/Library/MobileBluetooth 2>&1 | head -40; ls -la /private/var/mobile/Library/Preferences 2>&1 | grep -i -E "blue|bt"'
  r 11-audio-fw   'ls /System/Library/Frameworks 2>&1 | grep -i -E "audio|av|core"; echo ---; ls /System/Library/PrivateFrameworks 2>&1 | grep -i -E "bluetooth|audio|airplay|mediaremote|celestial|mediaserver"; echo ---; ls /usr/sbin /usr/libexec 2>&1 | grep -i -E "mediaserver|audio|airplay|coreaudio"'
  r 12-daemon-plists 'for f in /System/Library/LaunchDaemons/com.apple.B*.plist /System/Library/LaunchDaemons/*ediaserver*.plist /System/Library/LaunchDaemons/*udio*.plist; do echo "== $f"; ls -la "$f" 2>&1; done'
  say "recon done -> $OUT/recon/"
}

cmd_recon2() {
  r 20-etc-bluetool 'ls -laR /etc/bluetool /usr/share/bluetool /private/etc/bluetool 2>&1 | head -40'
  r 21-kexts        'ls /System/Library/Extensions 2>&1 | grep -i -E "blue|uart|serial|bcm"; echo ---; kextstat 2>&1 | grep -i -E "blue|uart|bcm"'
  r 22-otool-btsrv  'otool -L /usr/sbin/BTServer 2>&1; echo ---; otool -Iv /usr/sbin/BTServer 2>&1 | grep -i -E "socket|connect|ioctl|open|termios|tcsetattr|xpc|IOKit" | head -60'
  r 23-otool-btool  'otool -L /usr/sbin/BlueTool 2>&1; echo ---; otool -Iv /usr/sbin/BlueTool 2>&1 | grep -i -E "socket|connect|ioctl|open|termios|tcsetattr|xpc|IOKit|IORegistry" | head -60'
  r 24-uart-strings 'grep -a -o -E "com\.apple\.[A-Za-z.]*(uart|bluetooth)[A-Za-z.]*" /usr/sbin/BTServer /usr/sbin/BlueTool | sort -u'
  r 25-mediaserver  'cat /System/Library/LaunchDaemons/com.apple.mediaserverd.plist 2>&1 | head -c 2600 | plutil -p - 2>&1 | head -60'
  say "recon2 done -> $OUT/recon/2*.txt"
}

build_tool() { # build_tool <name> [extra link flags]  (tools/<name>.c -> out/bin/<name>, fake-signed)
  local name="$1"; shift
  [ -d "$SDK" ] || { say "SDK missing: $SDK (set JFTV, or run JellyfinTV/tools/setup-sdk.sh)"; return 1; }
  mkdir -p "$OUT/bin"
  clang -target armv7-apple-ios8.0 -isysroot "$SDK" -Os -g -Wall -Wno-deprecated-declarations \
    -o "$OUT/bin/$name" "$HERE/tools/$name.c" -Wl,-w -Wl,-undefined,dynamic_lookup "$@" || return 1
  ldid -S "$OUT/bin/$name" || return 1
  say "built $OUT/bin/$name"
}

push_tool() { # push_tool <name> -> /var/mobile/bt/<name>
  # rm first: overwriting a previously-run binary in place keeps its inode and iOS then SIGKILLs it (stale cached code signature)
  run "mkdir -p /var/mobile/bt && rm -f /var/mobile/bt/$1 && cat > /var/mobile/bt/$1 && chmod 755 /var/mobile/bt/$1" < "$OUT/bin/$1" \
    && say "pushed /var/mobile/bt/$1"
}

cmd_probe() {
  build_tool probe_ctl && push_tool probe_ctl || return 1
  mkdir -p "$OUT/recon"
  say "running probe_ctl (connect-only, never writes). If BT remote dies: killall BTServer BlueTool, or reboot."
  run_t 40 '/var/mobile/bt/probe_ctl com.apple.uart.bluetooth 3 2>&1' | tee "$OUT/recon/30-probe-ctl.txt"
}

cmd_hci() {
  say "This UNLOADS com.apple.BTServer and leaves it unloaded (BT remote/keyboard drop; IR remote and SSH stay up)."
  say "Runs hci_probe (read-only HCI commands on the BT UART). The reload command is printed at the end."
  if [ "${HCI_YES:-}" != 1 ]; then
    read -r -p "Proceed? [y/N] " ans
    case "$ans" in y|Y) ;; *) say aborted; return 1 ;; esac
  fi
  build_tool hci_probe && push_tool hci_probe || return 1
  mkdir -p "$OUT/recon"
  run_t 60 'P=/System/Library/LaunchDaemons/com.apple.BTServer.plist
echo "== before"; ps aux | grep -E "BlueTool|BTServer" | grep -v grep
launchctl unload $P 2>&1; sleep 2
echo "== after unload"; ps aux | grep -E "BlueTool|BTServer" | grep -v grep
/var/mobile/bt/hci_probe 0 3 3000000 2>&1
echo "== done (BTServer left unloaded)"' | tee "$OUT/recon/31-hci-probe.txt"
  reload_hint
}

cmd_bluetool() {
  say "UNLOADS com.apple.BTServer and leaves it unloaded; runs BlueTool CLI + hci_probe. Reload command printed at the end."
  say "Commands used: device -D -S, hci info, wake on/off. BT_BOOT=1 adds 'BlueTool -F boot' (power-cycles chip, loads fw: what BTServer triggers itself)."
  if [ "${HCI_YES:-}" != 1 ]; then
    read -r -p "Proceed? [y/N] " ans
    case "$ans" in y|Y) ;; *) say aborted; return 1 ;; esac
  fi
  build_tool hci_probe && push_tool hci_probe || return 1
  mkdir -p "$OUT/recon"
  local script
  script=$(cat <<'EOS'
P=/System/Library/LaunchDaemons/com.apple.BTServer.plist
B=/var/mobile/bt
BT=/usr/sbin/BlueTool
t() { "$@" < /dev/null 2>&1 & p=$!; ( sleep 20; kill -9 $p 2>/dev/null ) & w=$!; wait $p; kill $w 2>/dev/null; }
printf "device -D -S\nhci info\n" > $B/t1.script
printf "device -D -S\nwake on\nhci info\nwake off\n" > $B/t2.script
echo "== unload"; launchctl unload $P; sleep 2
ps aux | grep -E "BlueTool|BTServer" | grep -v grep
echo "== t1: BlueTool device + hci info"; t $BT -f $B/t1.script
echo "== hci_probe (replays the BlueTool recipe)"; t $B/hci_probe 0 3 3000000
echo "== t2: BlueTool with wake on"; t $BT -f $B/t2.script
EOS
)
  if [ "${BT_BOOT:-0}" = 1 ]; then
    script="$script"$'\n''echo "== boot: BlueTool -F boot"; t $BT -F boot'$'\n''echo "== t1 after boot"; t $BT -f $B/t1.script'$'\n''echo "== hci_probe after boot"; t $B/hci_probe 0 3 3000000'
  fi
  script="$script"$'\n''echo "== done (BTServer left unloaded)"'
  run_t 170 "$script" | tee "$OUT/recon/32-bluetool-cli.txt"
  reload_hint
}

cmd_link() {
  say "unloading BTServer (left unloaded; the reload command is printed at the end)"
  build_tool hci_probe && push_tool hci_probe || return 1
  mkdir -p "$OUT/recon"
  run_t 90 'P=/System/Library/LaunchDaemons/com.apple.BTServer.plist
B=/var/mobile/bt
t() { "$@" < /dev/null 2>&1 & p=$!; ( sleep 40; kill -9 $p 2>/dev/null ) & w=$!; wait $p; kill $w 2>/dev/null; }
echo "== unload"; launchctl unload $P 2>&1; sleep 2
ps aux | grep -E "BlueTool|BTServer" | grep -v grep
echo "== hci_probe"; t $B/hci_probe 0 3 3000000
echo "== done (BTServer left unloaded)"' | tee "$OUT/recon/34-link.txt"
  reload_hint
}

build_dylib() { # build_dylib <name>   (tools/<name>.c -> out/bin/<name>.dylib, fake-signed)
  [ -d "$SDK" ] || { say "SDK missing: $SDK"; return 1; }
  mkdir -p "$OUT/bin"
  clang -dynamiclib -target armv7-apple-ios8.0 -isysroot "$SDK" -Os -g -Wall -Wno-deprecated-declarations \
    -o "$OUT/bin/$1.dylib" "$HERE/tools/$1.c" -Wl,-w -Wl,-undefined,dynamic_lookup || return 1
  ldid -S "$OUT/bin/$1.dylib" || return 1
  say "built $OUT/bin/$1.dylib"
}

cmd_trace() {
  say "UNLOADS com.apple.BTServer and leaves it unloaded; runs BlueTool with trace.dylib injected. Reload command printed at the end."
  say "Script: device -D -S / wake on / hci info / wake off (the one that worked). If dyld refuses the dylib, output says so."
  if [ "${HCI_YES:-}" != 1 ]; then
    read -r -p "Proceed? [y/N] " ans
    case "$ans" in y|Y) ;; *) say aborted; return 1 ;; esac
  fi
  build_dylib trace && push_tool trace.dylib || return 1
  mkdir -p "$OUT/recon"
  local script
  script=$(cat <<'EOS'
P=/System/Library/LaunchDaemons/com.apple.BTServer.plist
B=/var/mobile/bt
BT=/usr/sbin/BlueTool
t() { "$@" < /dev/null 2>&1 & p=$!; ( sleep 25; kill -9 $p 2>/dev/null ) & w=$!; wait $p; kill $w 2>/dev/null; }
printf "device -D -S\nwake on\nhci info\nwake off\n" > $B/t2.script
rm -f $B/trace.log
echo "== unload"; launchctl unload $P; sleep 2
echo "== traced BlueTool t2"
export DYLD_INSERT_LIBRARIES=$B/trace.dylib BT_TRACE_LOG=$B/trace.log
t $BT -f $B/t2.script
unset DYLD_INSERT_LIBRARIES BT_TRACE_LOG
echo "== trace.log ($(wc -l < $B/trace.log 2>/dev/null) lines)"
cat $B/trace.log 2>&1
echo "== done (BTServer left unloaded)"
EOS
)
  run_t 90 "$script" | tee "$OUT/recon/33-trace.txt"
  reload_hint
}

# callers <asm-file> <label> <hex-addr-of-stub> : lines around each call to that stub
callers() {
  grep -n -B12 -A6 -E "(bl|blx|b)[[:space:]]+0x0*$3([^0-9a-f]|$)" "$1" | head -600 > "$OUT/$2.txt"
  say "$2: $(grep -c -E "(bl|blx|b)[[:space:]]+0x0*$3([^0-9a-f]|$)" "$1") call sites -> $OUT/$2.txt"
}

cmd_disasm() {
  command -v otool >/dev/null || { say "otool missing (Xcode command line tools)"; return 1; }
  mkdir -p "$OUT"
  otool -tvV "$BLUETOOL" > "$OUT/BlueTool.s" 2>"$OUT/BlueTool.s.err" || say "otool BlueTool failed, see BlueTool.s.err"
  otool -tvV "$BTSERVER" > "$OUT/BTServer.s" 2>"$OUT/BTServer.s.err" || say "otool BTServer failed, see BTServer.s.err"
  # stub addresses from recon/22 + 23 (otool -Iv): BlueTool socket 1c4f4 connect 1c2e4 ioctl 1c404;
  # BTServer socket 19fcb4 connect 19faa4 ioctl 19fb78
  callers "$OUT/BlueTool.s" BlueTool.socket-callers 1c4f4
  callers "$OUT/BlueTool.s" BlueTool.connect-callers 1c2e4
  callers "$OUT/BlueTool.s" BlueTool.ioctl-callers 1c404
  callers "$OUT/BTServer.s" BTServer.socket-callers 19fcb4
  callers "$OUT/BTServer.s" BTServer.connect-callers 19faa4
}

cmd_stty() {
  say "reading UART termios; this OPENS /dev/cu.bluetooth (no writes). BlueTool keeps running."
  mkdir -p "$OUT/recon"
  {
    echo '# stty -a -f /dev/cu.bluetooth'
    run_t 15 'stty -a -f /dev/cu.bluetooth 2>&1'
    echo '# stty -g -f /dev/cu.bluetooth'
    run_t 15 'stty -g -f /dev/cu.bluetooth 2>&1'
    echo '# stty -a < /dev/cu.bluetooth'
    run_t 15 'stty -a < /dev/cu.bluetooth 2>&1'
  } 2>&1 | tee "$OUT/recon/13-stty.txt"
}

cmd_extract() {
  [ -f "$BLUETOOL" ] || { say "missing $BLUETOOL"; return 1; }
  mkdir -p "$OUT"
  "$PY" "$HERE/tools/analyze_bluetool.py" --bluetool "$BLUETOOL" --btserver "$BTSERVER" --out "$OUT"
}

# ---- A2DP sink port (BTstack). See A2DP_SINK_PROGRESS.md ----
BTSTACK_COMMIT=8084741
VENDOR="$HERE/vendor/btstack"

cmd_btstack_fetch() {
  command -v git >/dev/null || { say "git missing"; return 1; }
  if [ -d "$VENDOR/src" ]; then say "vendor/btstack present ($(cat "$VENDOR/../BTSTACK_COMMIT" 2>/dev/null))"; return 0; fi
  mkdir -p "$HERE/vendor"
  git clone -q https://github.com/bluekitchen/btstack.git "$VENDOR" || return 1
  git -C "$VENDOR" checkout -q "$BTSTACK_COMMIT" || return 1
  git -C "$VENDOR" rev-parse HEAD > "$HERE/vendor/BTSTACK_COMMIT"
  rm -rf "$VENDOR/.git"   # keep it a plain tree so this repo's 'git add .' does not make a gitlink
  say "fetched BTstack $(cat "$HERE/vendor/BTSTACK_COMMIT") (personal/non-commercial license, see vendor/btstack/LICENSE)"
}

cmd_btsink_build() {
  cmd_btstack_fetch || return 1
  [ -d "$SDK" ] || { say "SDK missing: $SDK"; return 1; }
  local obj="$OUT/btsink-obj" f o objs="" rc=0
  mkdir -p "$obj" "$OUT/bin"
  local CF="-target armv7-apple-ios8.0 -isysroot $SDK -Os -g -std=gnu99 -Wall -Wno-unused -Wno-deprecated-declarations -include $HERE/btsink/ios_compat.h \
    -I$HERE/btsink -I$VENDOR/src -I$VENDOR/src/classic -I$VENDOR/platform/posix -I$VENDOR/platform/embedded -I$VENDOR/3rd-party/bluedroid/decoder/include -I$VENDOR/3rd-party/bluedroid/encoder/include"
  while read -r f; do
    case "$f" in ''|'#'*) continue ;; esac
    o="$obj/$(basename "$f").o"; objs="$objs $o"
    # shellcheck disable=SC2086
    clang $CF -c "$VENDOR/$f" -o "$o" || rc=1
  done < "$HERE/btsink/sources.txt"
  for f in btsink_main btstack_uart_ctl a2dp audio_out media_ctl device_ctl state_sock chip_boot; do
    # shellcheck disable=SC2086
    clang $CF -c "$HERE/btsink/$f.c" -o "$obj/$f.o" || rc=1; objs="$objs $obj/$f.o"
  done
  # firmware set for the chip (chip_boot.c picks one at run time): every unique blob from out/hcd, linked in
  "$PY" "$HERE/tools/hcd_table.py" "$OUT/hcd" "$obj/chip_fw_data.s" "$obj/chip_fw.c" || rc=1
  clang -target armv7-apple-ios8.0 -isysroot "$SDK" -c "$obj/chip_fw_data.s" -o "$obj/chip_fw_data.o" || rc=1
  # shellcheck disable=SC2086
  clang $CF -c "$obj/chip_fw.c" -o "$obj/chip_fw.o" || rc=1; objs="$objs $obj/chip_fw_data.o $obj/chip_fw.o"
  [ "$rc" = 0 ] || { say "compile errors above"; return 1; }
  # shellcheck disable=SC2086
  clang -target armv7-apple-ios8.0 -isysroot "$SDK" $objs -o "$OUT/bin/btsink" -Wl,-w -Wl,-undefined,dynamic_lookup -framework AudioToolbox -framework CoreFoundation -framework IOKit || return 1
  # dynamic_lookup hides missing symbols until run time. Fail on any undefined symbol that the SDK's libSystem /
  # AudioToolbox / CoreFoundation stubs do not export (mem*/str* are libSystem but missing from the patched stubs).
  local undef
  undef="$(comm -23 <(nm -u "$OUT/bin/btsink" | awk '{print $NF}' | sort -u) \
    <(cat "$SDK"/usr/lib/libSystem.tbd "$SDK"/usr/lib/system/*.tbd "$SDK"/System/Library/Frameworks/AudioToolbox.framework/*.tbd "$SDK"/System/Library/Frameworks/CoreFoundation.framework/*.tbd "$SDK"/System/Library/Frameworks/IOKit.framework/*.tbd 2>/dev/null \
      | tr ',[] ' '\n' | grep '^_' | sort -u) | grep -vE '^(_mem(cmp|cpy|move|set)|_str(n?cmp|r?chr|cspn)|dyld_stub_binder)$' || true)"
  [ -z "$undef" ] || { say "undefined symbols (missing source in sources.txt?):"; echo "$undef"; return 1; }
  ldid -S "$OUT/bin/btsink" || return 1
  say "built $OUT/bin/btsink"
}

# btsink [seconds]: UNLOADS BTServer (left unloaded), runs the S2 scan/discoverable daemon.
cmd_btsink() {
  say "UNLOADS com.apple.BTServer (left unloaded) and runs btsink: discoverable as '${BTSINK_NAME:-Apple TV (BT sink)}' + inquiry scan for ${BTSINK_SECS:-60}s."
  if [ "${HCI_YES:-}" != 1 ]; then
    read -r -p "Proceed? [y/N] " ans
    case "$ans" in y|Y) ;; *) say aborted; return 1 ;; esac
  fi
  cmd_btsink_build && push_tool btsink || return 1
  mkdir -p "$OUT/recon"
  local secs="${BTSINK_SECS:-60}"
  [ "${BTSINK_UNTIL_REQUEST:-0}" = 1 ] && secs="${BTSINK_SECS:-600}"
  run_t $((secs + 40)) "P=/System/Library/LaunchDaemons/com.apple.BTServer.plist
launchctl unload \$P 2>&1; killall btsink 2>/dev/null; sleep 2
BTSINK_NAME='${BTSINK_NAME:-Apple TV (BT sink)}' BTSINK_SCAN='${BTSINK_SCAN:-}' BTSINK_UNTIL_REQUEST='${BTSINK_UNTIL_REQUEST:-0}' BTSINK_PAIR='${BTSINK_PAIR:-}' BTSINK_FORGET='${BTSINK_FORGET:-0}' BTSINK_HCIDUMP='${BTSINK_HCIDUMP:-0}' BTSINK_WAV='${BTSINK_WAV:-}' /var/mobile/bt/btsink $secs 2>&1
rc=\$?; echo \"== exit \$rc (BTServer left unloaded)\"
[ \$rc -ge 128 ] && { echo \"== killed by signal \$((rc-128)); ls + dmesg tail:\"; ls -l /var/mobile/bt/btsink; dmesg 2>&1 | tail -15; }" | tee "$OUT/recon/40-btsink.txt"
  reload_hint
}

# tone [seconds] [hz]: S7a. CoreAudio/AudioQueue sine, no Bluetooth. Env TONE_SESSION=0, TONE_RATE.
cmd_tone() {
  build_tool tone -framework AudioToolbox -framework CoreFoundation && push_tool tone || return 1
  mkdir -p "$OUT/recon"
  local secs="${2:-5}" hz="${3:-440}"
  run_t $((secs + 30)) "TONE_SESSION='${TONE_SESSION:-1}' TONE_RATE='${TONE_RATE:-44100}' /var/mobile/bt/tone $secs $hz 2>&1; echo \"== exit \$?\"" | tee "$OUT/recon/50-tone.txt"
}

# btsink-start: service mode in the background on the box (nohup, no time limit). Log: /var/mobile/bt/btsink.log.
# UNLOADS BTServer (left unloaded). btsink-stop sends SIGTERM (clean HCI power-off). btsink-log prints the log tail.
SVC_PLIST=/Library/LaunchDaemons/com.bluetoothtv.btsink.plist   # S8 service (make -C app install-service)
cmd_btsink_start() {
  cmd_btsink_build || return 1
  # Service installed: launchd owns btsink (KeepAlive). Restart through launchctl, never start a second copy.
  if run "test -f $SVC_PLIST"; then
    run "launchctl unload $SVC_PLIST; sleep 2; rm -f /var/mobile/bt/btsink" && push_tool btsink || return 1
    run "launchctl load $SVC_PLIST; sleep 4; ps ax | grep -v grep | grep btsink; tail -5 /var/mobile/bt/btsink.log"
    say "btsink runs under launchd (com.bluetoothtv.btsink). BTSINK_* overrides are ignored in this mode."
    return 0
  fi
  push_tool btsink || return 1
  run "launchctl unload $BT_PLIST 2>/dev/null; killall btsink 2>/dev/null; sleep 2
cd /var/mobile/bt && export BTSINK_NAME='${BTSINK_NAME:-Apple TV (BT sink)}' BTSINK_SCAN=0 BTSINK_HCIDUMP='${BTSINK_HCIDUMP:-0}' BTSINK_WAV='${BTSINK_WAV:-}'
( nohup /var/mobile/bt/btsink 0 > /var/mobile/bt/btsink.log 2>&1 < /dev/null & )
sleep 3; ps ax | grep -v grep | grep btsink; tail -5 /var/mobile/bt/btsink.log"
  reload_hint
}
cmd_btsink_stop() { run "test -f $SVC_PLIST && launchctl unload $SVC_PLIST; killall -TERM btsink 2>/dev/null; sleep 2; ps ax | grep -v grep | grep btsink; tail -3 /var/mobile/bt/btsink.log"; }
cmd_btsink_log() { run "tail -n ${LINES_N:-80} /var/mobile/bt/btsink.log; echo; cat /var/mobile/bt/nowplaying.json 2>/dev/null"; }

# commit_stage <name>: after a stage finishes OK -> git add . && git commit -m "Stage <name> Complete"
# --allow-empty so every completed run leaves a marker even if outputs are byte-identical.
# A commit failure (e.g. no git user configured) is reported but never fails the stage.
commit_stage() {
  [ "${BT_NOCOMMIT:-0}" = 1 ] && return 0   # set by app/Makefile (make install builds btsink through this script)
  command -v git >/dev/null 2>&1 || { say "git not found, skipping commit"; return 0; }
  (
    cd "$HERE" || exit 0
    [ -d .git ] || git init -q
    git add . && git commit -q --allow-empty -m "Stage $1 Complete" \
      && say "git: Stage $1 Complete" \
      || say "git commit failed (git user.name/user.email set?). Stage output is intact."
  )
  return 0
}

# stage <name> <function>: run the stage; commit only if it returned success.
# NB: stages that end in `| tee` return tee's status, so "Complete" means "ran to the end",
# not "the result was good". Read the stage's output file.
stage() { "$2" && commit_stage "$1"; }

step="${1:-}"
case "$step" in
  ping)     stage ping cmd_ping ;;
  verify)   stage verify cmd_verify ;;
  backup)   stage backup cmd_backup ;;
  recon)    stage recon cmd_recon ;;
  recon2)   stage recon2 cmd_recon2 ;;
  disasm)   stage disasm cmd_disasm ;;
  probe)    stage probe cmd_probe ;;
  hci)      stage hci cmd_hci ;;
  bluetool) stage bluetool cmd_bluetool ;;
  trace)    stage trace cmd_trace ;;
  link)     stage link cmd_link ;;
  extract)  stage extract cmd_extract ;;
  btstack-fetch) stage btstack-fetch cmd_btstack_fetch ;;
  btsink-build)  stage btsink-build cmd_btsink_build ;;
  btsink)        stage btsink cmd_btsink ;;
  btsink-start)  stage btsink-start cmd_btsink_start ;;
  btsink-stop)   cmd_btsink_stop ;;
  btsink-log)    cmd_btsink_log ;;
  stty)     stage stty cmd_stty ;;
  tone)     stage tone cmd_tone "$@" ;;
  all)      stage ping cmd_ping && stage verify cmd_verify && stage backup cmd_backup \
              && stage recon cmd_recon && stage extract cmd_extract ;;
  *) awk 'NR>1 && /^#/ { sub(/^# ?/, ""); print; next } NR>1 { exit }' "$0"; exit 1 ;;
esac
