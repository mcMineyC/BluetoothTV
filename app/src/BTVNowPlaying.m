// BTVNowPlaying: publishes the Bluetooth source (AVRCP metadata pushed by btsink) to FRKit's system-wide now playing
// (FRKMediaCenter), so every FRKit app on the box can show and control it, and FRKit's Now Playing screen for it.
// Remote: Play/Pause or Select = play/pause, Left/Right = previous/next, Up/Down = volume (AVRCP absolute volume, the
// phone's slider follows), Play/Pause held = options and the other sources, Menu = close.
// Sources without metadata (a Mac sends none, S6) show "Bluetooth Audio" and the device name.

#import "BTV.h"

static FRKMediaSource *gSource;
static BOOL gHasPlayed;                 // since the device connected
static NSString *gStatus;               // status and volume shown right after a command, until the source confirms
static double gStatusAt, gVolumeAt;
static NSInteger gVolume;

static double Now(void) { return [NSDate date].timeIntervalSince1970; }

static NSString *CurrentStatus(void) {
    NSString *s = BTVStr([BTVBridge shared].np, @"status");
    if (gStatus && Now() - gStatusAt < 3 && ![s isEqualToString:gStatus]) return gStatus;
    gStatus = nil;
    return s;
}

// btsink writes every cover to a new path, so a path is read once. Nil results are retried.
static NSData *Artwork(void) {
    static NSString *path;
    static NSData *data;
    NSString *p = BTVStr([BTVBridge shared].np, @"artwork");
    if (!data || ![p isEqualToString:path]) {
        path = p;
        data = p.length ? [NSData dataWithContentsOfFile:p] : nil;
    }
    return data;
}

static FRKMediaStatus *MediaStatus(void) {
    BTVBridge *b = [BTVBridge shared];
    NSDictionary *np = b.np;
    NSString *title = BTVStr(np, @"title");
    // A connected device that has nothing loaded is not a source yet.
    if (!b.running || !BTVBool(np, @"connected") || !(title.length || gHasPlayed)) return nil;

    NSString *device = [b nameForAddress:BTVStr(np, @"device")], *artist = BTVStr(np, @"artist");
    FRKMediaStatus *s = [[FRKMediaStatus alloc] init];
    s.info.title = title.length ? title : @"Bluetooth Audio";
    s.info.artist = artist.length || title.length ? artist : device;
    s.info.album = BTVStr(np, @"album");
    s.info.artworkData = Artwork();
    BOOL playing = [CurrentStatus() isEqualToString:@"playing"];
    s.state = playing ? FRKMediaPlaying : FRKMediaPaused;

    double length = BTVNum(np, @"length_ms"), pos = BTVNum(np, @"position_ms"), at = BTVNum(np, @"position_at");
    if (playing && [BTVStr(np, @"status") isEqualToString:@"playing"] && at > 0) pos += (Now() - at) * 1000;
    s.duration = length / 1000;
    s.position = length > 0 ? MIN(MAX(pos, 0), length) / 1000 : -1;
    NSInteger track = (NSInteger)BTVNum(np, @"track"), total = (NSInteger)BTVNum(np, @"total_tracks");
    if (track > 0 && total > 0) { s.index = track - 1; s.count = total; }
    s.volume = Now() - gVolumeAt < 1 ? gVolume : lround(BTVNum(np, @"volume") * 100 / 127);     // AVRCP: 0-127
    s.origin = [@"From " stringByAppendingString:device.length ? device : @"Bluetooth"];
    s.accent = [UIColor whiteColor];        // the Settings look's accent is too dark for a progress bar
    s.commands = FRKMediaMask(FRKMediaPlay) | FRKMediaMask(FRKMediaPause) | FRKMediaMask(FRKMediaNext) |
                 FRKMediaMask(FRKMediaPrevious) | FRKMediaMask(FRKMediaSetVolume);
    return s;
}

static void MediaCommand(FRKMediaCommand command, double value) {
    BTVBridge *b = [BTVBridge shared];
    switch (command) {
        case FRKMediaPlay:
        case FRKMediaPause:
            if (![b send:command == FRKMediaPlay ? @"play" : @"pause"]) return;
            gStatus = command == FRKMediaPlay ? @"playing" : @"paused";
            gStatusAt = Now();
            [gSource frkChanged];
            break;
        case FRKMediaNext: [b send:@"next"]; break;
        case FRKMediaPrevious: [b send:@"prev"]; break;
        case FRKMediaSetVolume:
            gVolume = MAX(0, MIN(100, lround(value)));
            if (![b send:[NSString stringWithFormat:@"vol %ld", lround(gVolume * 127 / 100.0)]]) return;
            gVolumeAt = Now();
            [gSource frkChanged];
            break;
        default: break;
    }
}

void BTVMediaStart(void) {
    if (gSource) return;
    gSource = [[FRKMediaSource alloc] initWithKind:@"music"];
    gSource.frkStatus = ^FRKMediaStatus *{ return MediaStatus(); };
    gSource.frkCommand = ^(FRKMediaCommand command, double value) { MediaCommand(command, value); };
    // FRKit opens Now Playing when the device starts playing, unless an app is open, and closes it on disconnect. A
    // pause shorter than the default 10 s doesn't count: the Mac flaps between playing and stopped (S6).
    gSource.frkOpensNowPlaying = YES;
    gSource.frkShouldOpen = ^BOOL{ return [BTVPrefs() boolForKey:@"autoNowPlaying"]; };
    void (^changed)(NSNotification *) = ^(NSNotification *n) {
        NSDictionary *np = [BTVBridge shared].np;
        if (!BTVBool(np, @"connected")) { gHasPlayed = NO; gStatus = nil; }
        else if ([BTVStr(np, @"status") isEqualToString:@"playing"]) gHasPlayed = YES;
        [gSource frkChanged];
    };
    [[NSNotificationCenter defaultCenter] addObserverForName:BTVStateChangedNotification object:nil queue:nil usingBlock:changed];
    changed(nil);
}

NSString *BTVMediaIdentifier(void) { return gSource.identifier; }

// ---- screen ---------------------------------------------------------------------
@implementation BTVNowPlaying

- (id)init {
    if ((self = [super init])) {
        self.frkEmptyText = ^NSString *{
            BTVBridge *b = [BTVBridge shared];
            NSString *device = BTVBool(b.np, @"connected") ? [b nameForAddress:BTVStr(b.np, @"device")] : nil;
            return device.length ? [NSString stringWithFormat:@"Nothing is playing.\n\nPlay something on “%@”.", device] : @"Nothing is playing.";
        };
    }
    return self;
}

@end
