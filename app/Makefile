# BluetoothTV appliance (S11) and its Settings hook. Built with FRKit, the submodule in ../FRKit
# (after a clone: git submodule update --init, then make sdk once).
#
#   make                     build/BluetoothTV.frappliance and build/BluetoothTVHook.dylib
#   make install IP=...      everything, persistent across reboots: btsink as a launchd service in place of Apple's
#                            BTServer (install-service), the appliance, and the Settings hook (install-hook)
#   make install-service IP=...   btsink + launchd job com.bluetoothtv.btsink; BTServer disabled (launchctl disable)
#   make uninstall-service IP=... back to Apple's stack: our job removed, BTServer enabled and loaded again
#   make install-hook IP=... copy the MobileSubstrate tweak (Settings > Bluetooth opens this app) and restart the UI
#   make uninstall-hook IP=...
#   make log IP=...          follow the app log (/var/mobile/Library/Logs/BluetoothTV.log)
#   make icon                regenerate Resources/AppIcon.png (needs swift)
#
# The app only reads /var/mobile/bt; btsink (installed by install-service) does the Bluetooth work.

NAME   := BluetoothTV
FRKIT  ?= ../FRKit
ICON   := Resources/AppIcon.png
IP     ?= 192.168.1.67

include $(FRKIT)/appliance.mk

HOOK      := $(BUILD_DIR)/BluetoothTVHook.dylib
HOOK_DEST := /Library/MobileSubstrate/DynamicLibraries

all: $(HOOK)

$(BUNDLE): $(ICON)

$(ICON): make-icon.swift
	@mkdir -p $(dir $(ICON))
	swift make-icon.swift $(dir $(ICON))

icon:
	@mkdir -p $(dir $(ICON))
	swift make-icon.swift $(dir $(ICON))

# The tweak: plain C/ObjC runtime calls only; MSHookMessageEx is looked up with dlsym at load time.
$(HOOK): ../hook/BluetoothTVHook.m | $(SDK)
	@mkdir -p $(BUILD_DIR)
	clang -target $(FRK_TARGET) -isysroot $(SDK) -fobjc-arc -Os -Wall -c $< -o $(BUILD_DIR)/BluetoothTVHook.o
	@# linked without -fobjc-arc, like the appliance: the driver would demand libarclite, which iOS 8 does not need
	clang -target $(FRK_TARGET) -isysroot $(SDK) -dynamiclib -undefined dynamic_lookup -Wl,-w -framework Foundation \
	  -install_name $(HOOK_DEST)/BluetoothTVHook.dylib -o $@ $(BUILD_DIR)/BluetoothTVHook.o
	ldid -S $@

install-hook: $(HOOK)
	cat $(HOOK) | $(ATV) $(IP) 'cat > $(HOOK_DEST)/BluetoothTVHook.dylib && chmod 755 $(HOOK_DEST)/BluetoothTVHook.dylib'
	cat ../hook/BluetoothTVHook.plist | $(ATV) $(IP) 'cat > $(HOOK_DEST)/BluetoothTVHook.plist; killall AppleTV; echo hook installed'

uninstall-hook:
	$(ATV) $(IP) 'rm -f $(HOOK_DEST)/BluetoothTVHook.dylib $(HOOK_DEST)/BluetoothTVHook.plist; killall AppleTV; echo hook removed'

# S8: btsink at boot instead of BTServer. bt.sh builds the daemon (BT_NOCOMMIT: no auto-commit from make).
BTSINK    := ../out/bin/btsink
SVC       := ../service
BT_PLIST  := /System/Library/LaunchDaemons/com.apple.BTServer.plist
OUR_PLIST := /Library/LaunchDaemons/com.bluetoothtv.btsink.plist

btsink:
	cd .. && BT_NOCOMMIT=1 HCI_YES=1 bash bt.sh btsink-build

install: install-service install-hook

install-service: btsink
	$(ATV) $(IP) 'launchctl unload $(OUR_PLIST) 2>/dev/null; killall -TERM btsink 2>/dev/null; sleep 2; mkdir -p /var/mobile/bt; rm -f /var/mobile/bt/btsink'
	cat $(BTSINK) | $(ATV) $(IP) 'cat > /var/mobile/bt/btsink && chmod 755 /var/mobile/bt/btsink'
	@# this unit's Bluetooth firmware comes from the box's own BlueTool; stops here if that fails, with Apple's stack intact
	$(ATV) $(IP) '/var/mobile/bt/btsink extract-fw'
	cat $(SVC)/btsink-service.sh | $(ATV) $(IP) 'cat > /var/mobile/bt/btsink-service.sh && chmod 755 /var/mobile/bt/btsink-service.sh'
	cat $(SVC)/com.bluetoothtv.btsink.plist | $(ATV) $(IP) 'cat > $(OUR_PLIST) && chown root:wheel $(OUR_PLIST) && chmod 644 $(OUR_PLIST)'
	@# iOS 8 launchd: "unload -w" stores nothing when the job is already unloaded; "disable" always does.
	$(ATV) $(IP) 'launchctl disable system/com.apple.BTServer; launchctl unload $(BT_PLIST) 2>/dev/null; killall BTServer 2>/dev/null; sleep 1; \
	  launchctl enable system/com.bluetoothtv.btsink; launchctl load -w $(OUR_PLIST); sleep 4; \
	  launchctl print-disabled system | grep -E "BTServer\"|btsink"; launchctl list | grep -E "btsink|BTServer$$"; tail -3 /var/mobile/bt/btsink.log'

uninstall-service:
	$(ATV) $(IP) 'launchctl unload -w $(OUR_PLIST); rm -f $(OUR_PLIST); launchctl enable system/com.apple.BTServer; \
	  launchctl load $(BT_PLIST); sleep 2; launchctl list | grep -E "btsink|BTServer$$"; echo "Apple Bluetooth stack back"'

.PHONY: icon install-hook uninstall-hook btsink install-service uninstall-service
