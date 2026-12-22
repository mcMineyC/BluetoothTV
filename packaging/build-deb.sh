#!/bin/bash
# Build everything and pack it as one .deb: the app, btsink with its launchd job, and the Settings hook.
#   packaging/build-deb.sh <version>      e.g. 1.2.0 or v1.2.0-beta1  -> out/BluetoothTV_<version>.deb
# Needs macOS with Xcode or its Command Line Tools, and ldid (brew install ldid). Fetches the iOS SDK if missing.
# Install on the Apple TV:  dpkg -i BluetoothTV_<version>.deb      Remove:  dpkg -r com.bluetoothtv
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"
V="${1:-}"; V="${V#v}"
[[ "$V" =~ ^[0-9]+(\.[0-9]+)*(-[A-Za-z0-9.]+)?$ ]] || { echo "usage: $0 <version>, like 1.2.0 or 1.2.0-beta1" >&2; exit 1; }
DEB_VERSION="${V/-/~}"                 # "~" sorts before the final release in dpkg

W="$ROOT/out/deb"; S="$W/root"; C="$W/control"
rm -rf "$W"; mkdir -p "$S" "$C"

sh FRKit/tools/setup-sdk.sh
SDK="$ROOT/FRKit/vendor/sdk/iPhoneOS9.3.sdk"
rm -f out/bin/btsink                   # never pack an old build
BT_NOCOMMIT=1 HCI_YES=1 JFTV="$ROOT/FRKit" bash bt.sh btsink-build
[ -f out/bin/btsink ]
# Own build folder: app/build is tracked in git, so make could take its old objects for current ones.
make -C app all SDK="$SDK" BUILD_DIR="$W/app" FRK_OBJDIR="$W/app/obj/frk"

A="$S/Applications/AppleTV.app"; KEY=com.apple.frontrow.appliance.bluetoothtv
SUBSTRATE="$S/Library/MobileSubstrate/DynamicLibraries"
DOC="$S/usr/share/doc/com.bluetoothtv"
mkdir -p "$A/Appliances" "$SUBSTRATE" "$S/Library/LaunchDaemons" "$S/var/mobile/bt" "$DOC"
cp -R "$W/app/BluetoothTV.frappliance" "$A/Appliances/"
for k in CFBundleVersion CFBundleShortVersionString; do
  /usr/libexec/PlistBuddy -c "Set :$k ${V%%-*}" "$A/Appliances/BluetoothTV.frappliance/Info.plist"
done
cp app/Resources/AppIcon.png "$A/$KEY@720p.png"
cp app/Resources/AppIcon.png "$A/$KEY@1080p.png"
cp "$W/app/BluetoothTVHook.dylib" hook/BluetoothTVHook.plist "$SUBSTRATE/"
cp service/com.bluetoothtv.btsink.plist "$S/Library/LaunchDaemons/"
cp out/bin/btsink service/btsink-service.sh "$S/var/mobile/bt/"
cp vendor/btstack/LICENSE "$DOC/BTstack-LICENSE"

find "$S" -type d -exec chmod 755 {} +
find "$S" -type f -exec chmod 644 {} +
chmod 755 "$S/var/mobile/bt/btsink" "$S/var/mobile/bt/btsink-service.sh" "$SUBSTRATE/BluetoothTVHook.dylib" \
  "$A/Appliances/BluetoothTV.frappliance/BluetoothTV"

sed -e "s/@VERSION@/$DEB_VERSION/" -e "s/@SIZE@/$(du -sk "$S" | cut -f1)/" packaging/debian/control.in > "$C/control"
for f in preinst postinst prerm postrm; do install -m 755 "packaging/debian/$f" "$C/$f"; done
chmod 644 "$C/control"

# A .deb is an ar archive of these three members, in this order. gzip: the box has dpkg 1.18.
pack() { COPYFILE_DISABLE=1 tar --format ustar --uid 0 --gid 0 --uname root --gname wheel -C "$1" -czf "$2" .; }
pack "$C" "$W/control.tar.gz"
pack "$S" "$W/data.tar.gz"
echo 2.0 > "$W/debian-binary"
OUT="$ROOT/out/BluetoothTV_$V.deb"
rm -f "$OUT"
(cd "$W" && ar -qcS "$OUT" debian-binary control.tar.gz data.tar.gz)
echo "built $OUT"
