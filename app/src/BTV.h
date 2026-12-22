// BluetoothTV appliance (S11): the UI for btsink. Built with FRKit (the FRKit submodule, see app/Makefile).
//
// Talks to the daemon only through files in /var/mobile/bt (docs/stages/S10-device-control.md):
//   bluetooth.json   power, visibility, paired and found devices, pairing prompt, last result
//   nowplaying.json  AVRCP state and metadata
//   btsink.cmd       FIFO, one command per line
//
// Screens: BTVHome (settings + device list, scans while visible), BTVDeviceMenu, BTVNowPlaying,
// BTVPairingPrompt. BTVPresenter runs for the life of AppleTV.app: it shows the pairing prompt, opens
// Now Playing when playback starts. The screen closes itself on disconnect.

#import "FRKit.h"

#define BTV_DIR @"/var/mobile/bt"

extern NSString *const BTVStateChangedNotification;

// AppleTV.app's screensaver manager (class dump: out/appletv/AppleTV.objc.txt)
@interface NSObject (BTVScreenSaver)
- (void)_dismissScreenSaver:(id)arg;    // does nothing when no saver is up
- (void)showScreenSaver;
@end

// ---- daemon bridge ------------------------------------------------------------
@interface BTVBridge : NSObject
+ (BTVBridge *)shared;
- (void)start;                                  // connect to btsink.sock, reconnect when it drops (idempotent)
@property (nonatomic, readonly) NSDictionary *bt;   // bluetooth state (as bluetooth.json), @{} while disconnected
@property (nonatomic, readonly) NSDictionary *np;   // now-playing state (as nowplaying.json), @{} while disconnected
@property (nonatomic, readonly) BOOL running;       // connected and btsink reports running
- (BOOL)send:(NSString *)command;               // NO when not connected
- (NSString *)nameForAddress:(NSString *)address;   // paired/found name, else the address
@end

// JSON helpers: nil/NSNull-safe accessors.
NSString *BTVStr(id dict, NSString *key);
BOOL BTVBool(id dict, NSString *key);
double BTVNum(id dict, NSString *key);
NSDictionary *BTVDictFor(id dict, NSString *key);
NSArray *BTVArray(id dict, NSString *key);

// ---- app settings and glyphs -------------------------------------------------
FRKSettings *BTVPrefs(void);                    // autoNowPlaying (BOOL, default YES)
CAShapeLayer *BTVRuneLayer(CGRect frame, UIColor *color, CGFloat lineWidth);   // Bluetooth logo
void BTVWake(void);                             // dismiss the screensaver
NSString *BTVKindLabel(NSString *kind);         // "phone" -> "Phone"

// ---- screens --------------------------------------------------------------------
// FRKit's stock Settings layout with the Bluetooth logo in the tile. Subclasses return their rows from
// -frkItems; -frkReload rebuilds them (called on every state change).
@interface BTVListScreen : FRKListScreen
@end

@interface BTVHome : BTVListScreen
@end

@interface BTVDeviceMenu : BTVListScreen
- (instancetype)initWithAddress:(NSString *)address;
@end

// FRKit's Now Playing screen, which shows any app's source.
@interface BTVNowPlaying : FRKNowPlaying
@end

// The connected device as a source in FRKit's system-wide now playing (FRKMediaCenter).
void BTVMediaStart(void);
NSString *BTVMediaIdentifier(void);

@interface BTVPairingPrompt : FRKScreen
@property (nonatomic, copy) NSDictionary *btvDemo;  // debug: show this instead of bluetooth.json's prompt
@end

// ---- presenter ------------------------------------------------------------------
@interface BTVPresenter : NSObject
+ (void)start;
+ (void)showNowPlaying;                         // user request (settings row, debug)
+ (void)userClosedNowPlaying;                   // don't reopen it by itself for now
+ (BRControllerStack *)stack;
@end
