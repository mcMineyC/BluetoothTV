// BTVPresenter: runs for the life of AppleTV.app (started from the bundle constructor).
//  - pairing prompt: pushed while bluetooth.json has a "pairing" request, popped when it is gone
//  - Now Playing: pushed when playback starts (a connection that is playing, or a change to "playing"),
//    and it closes itself when the source disconnects. Closing it with Menu suppresses the automatic opening until the
//    track changes, the device reconnects, or playback was stopped/paused for at least 10 s
//    (the Mac flaps between playing and stopped, S6). Not pushed over a video player.
//  - toasts for pairing and connection results

#import "BTV.h"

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
    BTVMediaStart();        // before the observer below, so the source is current when the presenter opens it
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

+ (void)showNowPlaying { [[self shared] presentAutomatically:NO]; }

+ (void)userClosedNowPlaying { [self shared]->_suppressed = YES; }

- (void)presentAutomatically:(BOOL)automatic {
    if (automatic) BTVWake();
    // Now Playing may already be in front, showing another app's source: this switches it to ours.
    [BTVNowPlaying frkPresentSource:BTVMediaIdentifier()];
    FRKLog(@"now playing shown (%@)", automatic ? @"automatic" : @"user");
}

// Our source is on a Now Playing screen somewhere in the stack, maybe under its options menu.
static BOOL Showing(void) {
    for (id c in [[[BTVPresenter stack] controllers] copy])
        if ([c respondsToSelector:@selector(frkShowSource:)] && [[c frkSource] isEqualToString:BTVMediaIdentifier()]) return YES;
    return NO;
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
        _suppressed = NO;
    } else {
        if (title.length && ![title isEqualToString:_title ?: @""]) _suppressed = NO;
        if (!playing && !_notPlayingSince) _notPlayingSince = now;
        if (playing && _notPlayingSince && now - _notPlayingSince >= 10) _suppressed = NO;
        if (!_connected) _suppressed = NO;
        if (playing && !wasPlaying && !_suppressed && [BTVPrefs() boolForKey:@"autoNowPlaying"]) {
            BOOL promptUp = gPrompt && [gPrompt frkAlive];
            if (!Showing() && !promptUp && !TopIsVideo()) [self presentAutomatically:YES];
        }
        if (playing) _notPlayingSince = 0;
    }
    _connected = connected;
    _status = status;
    _title = title;
}

@end
