// BTVPresenter: runs for the life of AppleTV.app (started from the bundle constructor).
//  - pairing prompt: pushed while bluetooth.json has a "pairing" request, popped when it is gone
//  - Now Playing: pushed when playback starts (a connection that is playing, or a change to "playing"),
//    popped when the source disconnects. Closing it with Menu suppresses the automatic opening until the
//    track changes, the device reconnects, or playback was stopped/paused for at least 10 s
//    (the Mac flaps between playing and stopped, S6). Not pushed over a video player.
//  - toasts for pairing and connection results

#import "BTV.h"

static __weak BTVNowPlaying *gNP;
static __weak BTVPairingPrompt *gPrompt;

@implementation BTVPresenter {
    BOOL _connected, _suppressed;
    NSString *_status, *_title;
    double _notPlayingSince, _resultAt;
}

+ (BTVPresenter *)shared {
    static BTVPresenter *p; static dispatch_once_t once;
    dispatch_once(&once, ^{ p = [[BTVPresenter alloc] init]; });
    return p;
}

+ (void)start {
    BTVPresenter *p = [self shared];
    BTVBridge *b = [BTVBridge shared];
    [b start];
    // whatever is already in the files when AppleTV.app starts is not news
    p->_resultAt = BTVNum(BTVDictFor(b.bt, @"result"), @"at");
    p->_connected = BTVBool(b.np, @"connected");
    p->_status = BTVStr(b.np, @"status");
    p->_title = BTVStr(b.np, @"title");
    [[NSNotificationCenter defaultCenter] addObserver:p selector:@selector(stateChanged) name:BTVStateChangedNotification object:nil];
    FRKLog(@"presenter started: running=%d connected=%d status=%@", b.running, p->_connected, p->_status);
}

+ (BRControllerStack *)stack { return FRKApplicationStack(); }

static id TopController(void) {
    @try { return [[BTVPresenter stack] peekController]; } @catch (NSException *e) { return nil; }
}

static BOOL TopIsVideo(void) {
    NSString *n = NSStringFromClass([TopController() class]);
    return [n rangeOfString:@"Player"].location != NSNotFound || [n rangeOfString:@"Video"].location != NSNotFound ||
           [n rangeOfString:@"Movie"].location != NSNotFound;
}

static void Toast(NSString *text) {
    id top = TopController();
    if ([top respondsToSelector:@selector(frkToast:)]) [top frkToast:text];
    else FRKToastNext(text);
}

+ (void)showNowPlayingFrom:(BRControllerStack *)stack {
    [[self shared] present:stack automatic:NO];
}

- (void)present:(BRControllerStack *)stack automatic:(BOOL)automatic {
    BTVNowPlaying *np = gNP;
    if (np && [np frkAlive]) {
        if (TopController() != np) { [np frkPop]; } else return;   // bring to front: pop and push again
    }
    np = [[BTVNowPlaying alloc] init];
    np.btvOpenedAutomatically = automatic;
    __weak BTVPresenter *weak = self;
    np.btvOnUserClose = ^{ BTVPresenter *p = weak; if (p) p->_suppressed = YES; };
    gNP = np;
    if (automatic) BTVWake();
    [stack ?: [BTVPresenter stack] pushController:np];
    FRKLog(@"now playing shown (%@)", automatic ? @"automatic" : @"user");
}

- (void)stateChanged {
    @try { [self update]; } @catch (NSException *e) { FRKLog(@"presenter: %@ %@", e, e.callStackSymbols); }
}

- (void)update {
    BTVBridge *b = [BTVBridge shared];
    NSDictionary *bt = b.bt, *np = b.np;
    double now = [NSDate date].timeIntervalSince1970;

    // ---- pairing prompt
    NSDictionary *pairing = b.running ? BTVDictFor(bt, @"pairing") : nil;
    BTVPairingPrompt *prompt = gPrompt;
    if (pairing && !(prompt && [prompt frkAlive])) {
        prompt = [[BTVPairingPrompt alloc] init];
        gPrompt = prompt;
        BTVWake();
        [[BTVPresenter stack] pushController:prompt];
        FRKLog(@"pairing prompt for %@ (%@)", BTVStr(pairing, @"address"), BTVStr(pairing, @"kind"));
    } else if (!pairing && prompt && [prompt frkAlive] && !prompt.btvDemo) {
        [prompt frkPop];
    }

    // ---- results
    NSDictionary *result = BTVDictFor(bt, @"result");
    double at = BTVNum(result, @"at");
    if (result && at > _resultAt + 0.001) {
        _resultAt = at;
        NSString *name = BTVStr(result, @"name").length ? BTVStr(result, @"name") : BTVStr(result, @"address");
        BOOL ok = BTVBool(result, @"ok");
        NSString *action = BTVStr(result, @"action");
        NSString *text = [action isEqualToString:@"pair"]
            ? (ok ? [NSString stringWithFormat:@"Paired with “%@”.", name] : [NSString stringWithFormat:@"Pairing with “%@” did not complete.", name])
            : (ok ? [NSString stringWithFormat:@"Connected to “%@”.", name] : [NSString stringWithFormat:@"Could not connect to “%@”.", name]);
        if (now - at < 15) Toast(text);
    }

    // ---- now playing
    BOOL connected = b.running && BTVBool(np, @"connected");
    NSString *status = BTVStr(np, @"status"), *title = BTVStr(np, @"title");
    BOOL playing = connected && [status isEqualToString:@"playing"];
    BOOL wasPlaying = _connected && [_status isEqualToString:@"playing"];
    if (!connected) {
        BTVNowPlaying *cur = gNP;
        if (cur && [cur frkAlive]) { [cur frkPop]; FRKLog(@"now playing closed: disconnected"); }
        _suppressed = NO;
    } else {
        if (title.length && ![title isEqualToString:_title ?: @""]) _suppressed = NO;
        if (!playing && !_notPlayingSince) _notPlayingSince = now;
        if (playing && _notPlayingSince && now - _notPlayingSince >= 10) _suppressed = NO;
        if (!_connected) _suppressed = NO;
        if (playing && !wasPlaying && !_suppressed && [BTVPrefs() boolForKey:@"autoNowPlaying"]) {
            BTVNowPlaying *cur = gNP;
            BOOL showing = cur && [cur frkAlive];
            BOOL promptUp = gPrompt && [gPrompt frkAlive];
            if (!showing && !promptUp && !TopIsVideo()) [self present:nil automatic:YES];
        }
        if (playing) _notPlayingSince = 0;
    }
    _connected = connected;
    _status = status;
    _title = title;
}

@end
