// BluetoothTVHook: MobileSubstrate tweak for AppleTV.app (bundle com.apple.lowtide, see BluetoothTVHook.plist).
//
// Settings > General > Bluetooth runs -[SettingsGeneralViewController _bluetoothSettingSelected], which builds
// the stock SettingsBluetoothController and pushes it (out/appletv/bluetoothSettingSelected.s). That screen
// talks to BTServer, which btsink replaces, so it has nothing to show. This hook opens the BluetoothTV
// appliance's screen instead: +[BTVAppliance btvOpenFromSettings:]. If the appliance is missing or not
// ready, the stock screen opens as before.
//
// Only this one method is hooked. Remove the dylib and plist (make -C app uninstall-hook) to undo it.

#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <dlfcn.h>

#define BTV_BUNDLE @"/Applications/AppleTV.app/Appliances/BluetoothTV.frappliance"

typedef void (*MSHookMessageEx_t)(Class cls, SEL sel, IMP replacement, IMP *original);

static void (*orig_bluetoothSettingSelected)(id self, SEL _cmd);

static Class ApplianceClass(void) {
    Class c = objc_getClass("BTVAppliance");
    if (!c) {
        // AppleTV.app loads appliances when it builds the main menu; load ours if that has not happened
        NSBundle *b = [NSBundle bundleWithPath:BTV_BUNDLE];
        if ([b load]) c = objc_getClass("BTVAppliance");
    }
    return c;
}

static void replaced_bluetoothSettingSelected(id self, SEL _cmd) {
    @try {
        Class c = ApplianceClass();
        SEL open = sel_registerName("btvOpenFromSettings:");
        if (c && class_respondsToSelector(object_getClass(c), open) &&
            ((BOOL (*)(id, SEL, id))objc_msgSend)(c, open, self))
            return;
        NSLog(@"[BluetoothTVHook] appliance not available, opening the stock Bluetooth screen");
    } @catch (NSException *e) {
        NSLog(@"[BluetoothTVHook] %@", e);
    }
    if (orig_bluetoothSettingSelected) orig_bluetoothSettingSelected(self, _cmd);
}

__attribute__((constructor))
static void BluetoothTVHookInit(void) {
    @autoreleasepool {
        Class settings = objc_getClass("SettingsGeneralViewController");
        SEL sel = sel_registerName("_bluetoothSettingSelected");
        if (!settings || !class_getInstanceMethod(settings, sel)) {
            NSLog(@"[BluetoothTVHook] SettingsGeneralViewController._bluetoothSettingSelected not found, not hooking");
            return;
        }
        void *substrate = dlopen("/Library/Frameworks/CydiaSubstrate.framework/CydiaSubstrate", RTLD_LAZY);
        MSHookMessageEx_t hook = substrate ? (MSHookMessageEx_t)dlsym(substrate, "MSHookMessageEx") : NULL;
        if (!hook) {
            NSLog(@"[BluetoothTVHook] MSHookMessageEx not found, not hooking");
            return;
        }
        hook(settings, sel, (IMP)replaced_bluetoothSettingSelected, (IMP *)&orig_bluetoothSettingSelected);
        NSLog(@"[BluetoothTVHook] Settings > Bluetooth opens BluetoothTV");
    }
}
