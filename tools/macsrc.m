// macsrc: drive the Mac as the test A2DP source for btsink (runs on the Mac, not the box).
//   clang -fobjc-arc -framework Foundation -framework IOBluetooth -framework CoreAudio tools/macsrc.m -o out/bin/macsrc
//   macsrc connect <aa-bb-cc-dd-ee-ff>     open the ACL (macOS then brings up A2DP/AVRCP itself)
//   macsrc disconnect <addr>
//   macsrc pair <addr>                    pair like a phone would: prints the code, accepts it on the Mac side
//   macsrc forget <addr>                  delete the Mac's pairing with that device (needed before a new pair)
//   macsrc outputs                         list output devices, * = default
//   macsrc route <name substring>          make that device the default output (and system output)
#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>
#import <IOBluetooth/IOBluetooth.h>

static NSString * dev_name(AudioObjectID d)
{
    CFStringRef n = NULL; UInt32 sz = sizeof(n);
    AudioObjectPropertyAddress a = {kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(d, &a, 0, NULL, &sz, &n)) return @"?";
    return (__bridge_transfer NSString *) n;
}

static BOOL has_output(AudioObjectID d)
{
    AudioObjectPropertyAddress a = {kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain};
    UInt32 sz = 0;
    return AudioObjectGetPropertyDataSize(d, &a, 0, NULL, &sz) == 0 && sz > 0;
}

static int outputs(const char * want)
{
    AudioObjectPropertyAddress a = {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 sz = 0;
    AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, NULL, &sz);
    AudioObjectID ids[64]; if (sz > sizeof(ids)) sz = sizeof(ids);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &sz, ids);
    AudioObjectID def = 0; UInt32 dsz = sizeof(def);
    AudioObjectPropertyAddress da = {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &da, 0, NULL, &dsz, &def);
    for (UInt32 i = 0; i < sz / sizeof(AudioObjectID); i++) {
        if (!has_output(ids[i])) continue;
        NSString * n = dev_name(ids[i]);
        if (!want) { printf("%c %u %s\n", ids[i] == def ? '*' : ' ', (unsigned) ids[i], n.UTF8String); continue; }
        if ([n rangeOfString:@(want) options:NSCaseInsensitiveSearch].location == NSNotFound) continue;
        OSStatus st = AudioObjectSetPropertyData(kAudioObjectSystemObject, &da, 0, NULL, sizeof(ids[i]), &ids[i]);
        AudioObjectPropertyAddress sa = {kAudioHardwarePropertyDefaultSystemOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        AudioObjectSetPropertyData(kAudioObjectSystemObject, &sa, 0, NULL, sizeof(ids[i]), &ids[i]);
        printf("default output -> %s (status %d)\n", n.UTF8String, (int) st);
        return st ? 1 : 0;
    }
    if (want) { printf("no output device matching '%s'\n", want); return 1; }
    return 0;
}

@interface Pairer : NSObject <IOBluetoothDevicePairDelegate>
@property BOOL done;
@property IOReturn result;
@end
@implementation Pairer
- (void)devicePairingUserConfirmationRequest:(id)p numericValue:(BluetoothNumericValue)v {
    printf("confirm code %06u: yes\n", (unsigned) v); fflush(stdout);
    [p replyUserConfirmation:YES];
}
- (void)devicePairingUserPasskeyNotification:(id)p passkey:(BluetoothPasskey)k { printf("passkey %06u\n", (unsigned) k); fflush(stdout); }
- (void)devicePairingPINCodeRequest:(id)p { printf("PIN requested\n"); [(IOBluetoothDevicePair *) p stop]; self.result = kIOReturnUnsupported; self.done = YES; }
- (void)devicePairingFinished:(id)p error:(IOReturn)e { self.result = e; self.done = YES; }
@end

int main(int argc, char ** argv)
{
    @autoreleasepool {
        if (argc < 2) { fprintf(stderr, "usage: macsrc connect|disconnect|pair|forget <addr> | outputs | route <name>\n"); return 2; }
        NSString * cmd = @(argv[1]);
        if ([cmd isEqual:@"outputs"]) return outputs(NULL);
        if ([cmd isEqual:@"route"] && argc > 2) return outputs(argv[2]);
        if (argc < 3) return 2;
        IOBluetoothDevice * d = [IOBluetoothDevice deviceWithAddressString:@(argv[2])];
        if (!d) { printf("bad address\n"); return 1; }
        if ([cmd isEqual:@"connect"]) {
            IOReturn r = [d openConnection];
            printf("openConnection %s: 0x%x, connected=%d\n", argv[2], r, d.isConnected);
            return r ? 1 : 0;
        }
        if ([cmd isEqual:@"forget"]) {
            SEL rm = NSSelectorFromString(@"remove");   // private; what the system's own Forget uses
            if (![d respondsToSelector:rm]) { printf("cannot forget: no -remove\n"); return 1; }
            ((void (*)(id, SEL)) [d methodForSelector:rm])(d, rm);
            [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1]];
            printf("forgotten, paired=%d\n", d.isPaired);
            return 0;
        }
        if ([cmd isEqual:@"pair"]) {
            Pairer * del = [Pairer new];
            IOBluetoothDevicePair * p = [IOBluetoothDevicePair pairWithDevice:d];
            p.delegate = del;
            IOReturn r = [p start];
            NSDate * end = [NSDate dateWithTimeIntervalSinceNow:45];
            while (!r && !del.done && end.timeIntervalSinceNow > 0)
                [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
            if (!r) r = del.done ? del.result : kIOReturnTimeout;
            printf("pair: 0x%x, paired=%d connected=%d\n", r, d.isPaired, d.isConnected);
            return r ? 1 : 0;
        }
        if ([cmd isEqual:@"disconnect"]) {
            IOReturn r = [d closeConnection];
            printf("closeConnection: 0x%x\n", r);
            return r ? 1 : 0;
        }
        return 2;
    }
}
