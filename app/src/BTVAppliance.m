// BluetoothTV appliance entry: main-menu icon, start-up (theme, btsink connection, presenter), the entry
// point used by the Substrate hook (hook/BluetoothTVHook.m) and debug-channel commands.

#import "BTV.h"
#import <objc/message.h>

@interface BTVAppliance : FRKAppliance
@end

@implementation BTVAppliance

+ (FRKApplianceConfig *)frkConfig {
    FRKApplianceConfig *c = [[FRKApplianceConfig alloc] init];
    c.name = @"Bluetooth";
    c.identifier = @"bluetoothtv";
    c.fallbackKey = @"com.apple.frontrow.appliance.bluetoothtv";
    c.preferredOrder = 30;
    c.rootScreenClass = [BTVHome class];
    return c;
}

// Called by BluetoothTVHook.dylib in place of -[SettingsGeneralViewController _bluetoothSettingSelected].
// Returns NO to let the stock Bluetooth screen open instead (toolkit not ready).
+ (BOOL)btvOpenFromSettings:(id)settingsController {
    if (!FRKRuntimeReady()) return NO;
    @try {
        BRControllerStack *stack = [settingsController respondsToSelector:@selector(stack)] ? [settingsController stack] : nil;
        if (!stack) stack = FRKApplicationStack();
        if (!stack) return NO;
        [stack pushController:[[BTVHome alloc] init]];
        FRKLog(@"opened from Settings");
        return YES;
    } @catch (NSException *e) {
        FRKLog(@"open from Settings failed: %@", e);
        return NO;
    }
}

@end

__attribute__((constructor))
static void BTVInit(void) {
    @autoreleasepool {
        if (!FRKRuntimeStart([FRKConfig configWithAppName:@"BluetoothTV"], nil)) return;
        [[FRKTheme shared] useSettingsLook];
        // AppleTV.app loads appliance bundles while it builds the main menu; start watching btsink once the
        // run loop is going, so the pairing prompt and Now Playing work without opening the app first
        dispatch_async(dispatch_get_main_queue(), ^{ [BTVPresenter start]; });

        // debug channel (FRKit tools/drive.sh <ip> BluetoothTV ...): home | np | prompt <kind> | send <command...>
        [FRKDebug registerCommand:@"home" handler:^(NSArray *args) {
            [FRKApplicationStack() pushController:[[BTVHome alloc] init]];
        }];
        [FRKDebug registerCommand:@"np" handler:^(NSArray *args) {
            [BTVPresenter showNowPlayingFrom:nil];
        }];
        [FRKDebug registerCommand:@"prompt" handler:^(NSArray *args) {
            NSString *kind = args.count ? args[0] : @"compare";
            BTVPairingPrompt *p = [[BTVPairingPrompt alloc] init];
            p.btvDemo = @{@"address": @"00:11:22:33:44:55", @"name": @"iPhone", @"kind": kind,
                          @"code": [kind isEqualToString:@"pin"] ? @"4821" : [kind isEqualToString:@"confirm"] ? @"" : @"482193"};
            [FRKApplicationStack() pushController:p];
        }];
        // hooktest: run the Settings row handler as the stock Settings screen would (tests the Substrate hook)
        [FRKDebug registerCommand:@"hooktest" handler:^(NSArray *args) {
            id s = [[objc_getClass("SettingsGeneralViewController") alloc] init];
            SEL sel = sel_registerName("_bluetoothSettingSelected");
            if ([s respondsToSelector:sel]) ((void (*)(id, SEL))objc_msgSend)(s, sel);
        }];
        // start the screensaver, to test that prompts and Now Playing dismiss it
        [FRKDebug registerCommand:@"saver" handler:^(NSArray *args) {
            [[BRC(ATVScreenSaverManager) singleton] showScreenSaver];
        }];
        [FRKDebug registerCommand:@"send" handler:^(NSArray *args) {
            [[BTVBridge shared] send:[args componentsJoinedByString:@" "]];
        }];
    }
}
