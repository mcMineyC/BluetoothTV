// BTVPresenter: runs for the life of AppleTV.app (started from the bundle constructor).
//  - pairing prompt: pushed while bluetooth.json has a "pairing" request, popped when it is gone
//  - toasts for pairing and connection results
// FRKit opens and closes Now Playing (see BTVMediaStart).

#import "BTV.h"

static __weak BTVPairingPrompt *gPrompt;

@implementation BTVPresenter {
    double _resultAt;
}

+ (BTVPresenter *)shared {
    static BTVPresenter *p; static dispatch_once_t once;
    dispatch_once(&once, ^{ p = [[BTVPresenter alloc] init]; });
    return p;
}

+ (void)start {
    BTVPresenter *p = [self shared];
    BTVBridge *b = [BTVBridge shared];
    BTVMediaStart();
    [b start];
    // whatever is already in the files when AppleTV.app starts is not news
    p->_resultAt = BTVNum(BTVDictFor(b.bt, @"result"), @"at");
    [[NSNotificationCenter defaultCenter] addObserver:p selector:@selector(stateChanged) name:BTVStateChangedNotification object:nil];
    FRKLog(@"presenter started: running=%d", b.running);
}

+ (BRControllerStack *)stack { return FRKApplicationStack(); }

static id TopController(void) {
    @try { return [[BTVPresenter stack] peekController]; } @catch (NSException *e) { return nil; }
}

static void Toast(NSString *text) {
    id top = TopController();
    if ([top respondsToSelector:@selector(frkToast:)]) [top frkToast:text];
    else FRKToastNext(text);
}

+ (void)showNowPlaying { [BTVNowPlaying frkPresentSource:BTVMediaIdentifier()]; }

- (void)stateChanged {
    @try { [self update]; } @catch (NSException *e) { FRKLog(@"presenter: %@ %@", e, e.callStackSymbols); }
}

- (void)update {
    BTVBridge *b = [BTVBridge shared];
    NSDictionary *bt = b.bt;
    double now = [NSDate date].timeIntervalSince1970;

    // ---- pairing prompt
    NSDictionary *pairing = b.running ? BTVDictFor(bt, @"pairing") : nil;
    BTVPairingPrompt *prompt = gPrompt;
    if (pairing && !(prompt && [prompt frkAlive])) {
        prompt = [[BTVPairingPrompt alloc] init];
        gPrompt = prompt;
        FRKWake();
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
}

@end
