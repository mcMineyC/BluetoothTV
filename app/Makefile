# BluetoothTV appliance (S11) and its Settings hook. Built with FRKit, the submodule in ../FRKit
# (after a clone: git submodule update --init, then make sdk once).
#
#   make                     build/BluetoothTV.frappliance and build/BluetoothTVHook.dylib
#   make install IP=...      copy the appliance to the Apple TV and restart its UI
#   make install-hook IP=... copy the MobileSubstrate tweak (Settings > Bluetooth opens this app) and restart the UI
#   make uninstall-hook IP=...
#   make log IP=...          follow the app log (/var/mobile/Library/Logs/BluetoothTV.log)
#   make icon                regenerate Resources/AppIcon.png (needs swift)
#
# Needs btsink running on the box (bash bt.sh btsink-start); the app only reads /var/mobile/bt.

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

.PHONY: icon install-hook uninstall-hook
