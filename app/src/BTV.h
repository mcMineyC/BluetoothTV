// BluetoothTV appliance (S11): the UI for btsink. Built with FRKit (../FRKit, see app/Makefile).
//
// Talks to the daemon only through files in /var/mobile/bt (docs/stages/S10-device-control.md):
//   bluetooth.json   power, visibility, paired and found devices, pairing prompt, last result
//   nowplaying.json  AVRCP state and metadata
//   btsink.cmd       FIFO, one command per line
//
// Screens: BTVHome (settings + device list, scans while visible), BTVDeviceMenu, BTVNowPlaying,
// BTVPairingPrompt. BTVPresenter runs for the life of AppleTV.app: it shows the pairing prompt, opens
// Now Playing when playback starts and closes it on disconnect.

#import "FRKit.h"

#define BTV_DIR @"/var/mobile/bt"

extern NSString *const BTVStateChangedNotification;

// ---- daemon bridge ------------------------------------------------------------
@interface BTVBridge : NSObject
+ (BTVBridge *)shared;
- (void)start;                                  // poll the state files (idempotent)
@property (nonatomic, readonly) NSDictionary *bt;   // bluetooth.json, @{} if missing
@property (nonatomic, readonly) NSDictionary *np;   // nowplaying.json, @{} if missing
@property (nonatomic, readonly) BOOL running;       // btsink is up
- (BOOL)send:(NSString *)command;               // NO when the FIFO has no reader
- (NSString *)nameForAddress:(NSString *)address;   // paired/found name, else the address
@end

// JSON helpers: nil/NSNull-safe accessors.
NSString *BTVStr(id dict, NSString *key);
BOOL BTVBool(id dict, NSString *key);
double BTVNum(id dict, NSString *key);
NSDictionary *BTVDictFor(id dict, NSString *key);
NSArray *BTVArray(id dict, NSString *key);

// ---- app settings and look ----------------------------------------------------
FRKSettings *BTVPrefs(void);                    // autoNowPlaying (BOOL, default YES)
void BTVApplyTheme(void);                       // the black and white look of the stock Settings screens
CAShapeLayer *BTVRuneLayer(CGRect frame, UIColor *color, CGFloat lineWidth);   // Bluetooth logo
CAShapeLayer *BTVPlayLayer(CGRect frame, UIColor *color);
CAShapeLayer *BTVPauseLayer(CGRect frame, UIColor *color);
void BTVWake(void);                             // dismiss the screensaver
NSString *BTVKindLabel(NSString *kind);         // "phone" -> "Phone"

// ---- sectioned list -------------------------------------------------------------
@interface BTVItem : NSObject
@property (nonatomic, copy) NSString *key, *title, *value;
@property (nonatomic) BOOL header;              // section caption, never focused
@property (nonatomic) BOOL inert;               // shown dimmed, never focused
@property (nonatomic) BOOL chevron;             // opens another screen: ">" on the right, like the stock rows
@property (nonatomic, copy) void (^action)(void);
+ (BTVItem *)header:(NSString *)title value:(NSString *)value;
+ (BTVItem *)note:(NSString *)title;
+ (BTVItem *)key:(NSString *)key title:(NSString *)title value:(NSString *)value action:(void (^)(void))action;
- (BTVItem *)withChevron;
@end

// The stock Settings focus: dark fill, white outline, soft white glow.
void BTVStyleFocus(UIView *view, BOOL focused);

@interface BTVList : UIView
@property (nonatomic, copy) NSArray *items;     // keeps focus on the same key across updates
@property (nonatomic, readonly) BTVItem *focusedItem;
- (void)move:(NSInteger)delta;
- (void)focusKey:(NSString *)key;
@end

// ---- screens --------------------------------------------------------------------
// Layout of the stock Settings screens: an icon tile on the left, the title over a list on the right.
// Subclasses return their rows from -btvItems; -btvReload rebuilds them (called on every state change).
@interface BTVListScreen : FRKScreen
@property (nonatomic, copy) NSString *btvTitle;
@property (nonatomic, readonly) BTVList *btvList;
- (NSArray *)btvItems;
- (void)btvReload;
@end

@interface BTVHome : BTVListScreen
@end

@interface BTVDeviceMenu : BTVListScreen
- (instancetype)initWithAddress:(NSString *)address;
@end

@interface BTVNowPlaying : FRKScreen
@property (nonatomic) BOOL btvOpenedAutomatically;
@property (nonatomic, copy) void (^btvOnUserClose)(void);
@end

@interface BTVPairingPrompt : FRKScreen
@property (nonatomic, copy) NSDictionary *btvDemo;  // debug: show this instead of bluetooth.json's prompt
@end

// ---- presenter ------------------------------------------------------------------
@interface BTVPresenter : NSObject
+ (void)start;
+ (void)showNowPlayingFrom:(BRControllerStack *)stack;   // user request (settings row, debug)
+ (BRControllerStack *)stack;
@end
