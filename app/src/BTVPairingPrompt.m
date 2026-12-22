// BTVPairingPrompt: shown by BTVPresenter on top of anything while btsink waits for a pairing decision.
// kind (bluetooth.json "pairing"):
//   compare   numeric comparison: both screens show the code, Pair / Don't Pair
//   confirm   the peer has no display (just works): Pair / Don't Pair
//   passkey   the peer has a keyboard: type the code there (Cancel only)
//   pin       legacy PIN pairing: type the PIN there (Cancel only)
//   accepted  we said yes, waiting for the link key: "Pairing…"
// Menu = Don't Pair. The daemon rejects the request by itself after about 28 s.

#import "BTV.h"

@implementation BTVPairingPrompt {
    UILabel *_title, *_message, *_code, *_hint;
    NSMutableArray *_buttons;        // UILabel
    NSArray *_actions;               // NSString command per button
    NSInteger _focus;
    NSString *_shownKey;
    UIActivityIndicatorView *_spinner;
}

- (void)frkBuild {
    [super frkBuild];
    CGSize s = self.frkRoot.bounds.size;
    CALayer *rune = BTVRuneLayer(CGRectMake((s.width - FRKP(70)) / 2, FRKP(70), FRKP(70), FRKP(70)), [UIColor whiteColor], FRKP(5));
    [self.frkRoot.layer addSublayer:rune];
    _title = FRKLabel(FRKLightFont(36), FRKColorText, 1);
    _title.textAlignment = NSTextAlignmentCenter;
    _title.frame = CGRectMake(0, FRKP(160), s.width, FRKP(46));
    [self.frkRoot addSubview:_title];
    _message = FRKLabel(FRKFont(22), FRKRGB(0xd1d1d6), 2);
    _message.textAlignment = NSTextAlignmentCenter;
    _message.frame = CGRectMake(FRKP(160), FRKP(220), s.width - FRKP(320), FRKP(60));
    [self.frkRoot addSubview:_message];
    _code = FRKLabel(FRKLightFont(104), FRKColorText, 1);
    _code.textAlignment = NSTextAlignmentCenter;
    _code.frame = CGRectMake(0, FRKP(290), s.width, FRKP(130));
    [self.frkRoot addSubview:_code];
    _hint = FRKLabel(FRKFont(20), FRKColorDim, 2);
    _hint.textAlignment = NSTextAlignmentCenter;
    _hint.frame = CGRectMake(FRKP(160), FRKP(430), s.width - FRKP(320), FRKP(56));
    [self.frkRoot addSubview:_hint];
    _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhiteLarge];
    _spinner.center = CGPointMake(s.width / 2, FRKP(360));
    _spinner.hidesWhenStopped = YES;
    [self.frkRoot addSubview:_spinner];
    _buttons = [NSMutableArray array];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(btvRefresh) name:BTVStateChangedNotification object:nil];
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (void)frkAppear:(BOOL)first {
    [super frkAppear:first];
    [self btvRefresh];
}

- (NSDictionary *)btvPairing {
    return _btvDemo ?: BTVDictFor([BTVBridge shared].bt, @"pairing");
}

static NSString *Spaced(NSString *code) {
    if (code.length == 6) return [NSString stringWithFormat:@"%@ %@", [code substringToIndex:3], [code substringFromIndex:3]];
    NSMutableString *m = [NSMutableString string];
    for (NSUInteger i = 0; i < code.length; i++) [m appendFormat:i ? @" %C" : @"%C", [code characterAtIndex:i]];
    return m;
}

- (void)btvSetButtons:(NSArray *)titles actions:(NSArray *)actions {
    for (UIView *v in _buttons) [v removeFromSuperview];
    [_buttons removeAllObjects];
    _actions = actions;
    CGSize s = self.frkRoot.bounds.size;
    CGFloat bw = FRKP(240), bh = FRKP(58), gap = FRKP(24);
    CGFloat x = (s.width - (titles.count * bw + (titles.count - 1) * gap)) / 2;
    for (NSUInteger i = 0; i < titles.count; i++) {
        UILabel *l = FRKLabel(FRKFont(24), FRKColorText, 1);
        l.textAlignment = NSTextAlignmentCenter;
        l.text = titles[i];
        l.layer.cornerRadius = FRKP(8);
        l.frame = CGRectMake(x + i * (bw + gap), FRKP(520), bw, bh);
        [self.frkRoot addSubview:l];
        [_buttons addObject:l];
    }
    _focus = 0;
    [self btvFocus];
}

- (void)btvFocus {
    for (NSUInteger i = 0; i < _buttons.count; i++) {
        UILabel *l = _buttons[i];
        BOOL on = (NSInteger)i == _focus;
        FRKStyleFocus(l, on);
        if (!on) l.layer.backgroundColor = FRKColorCard.CGColor;
        l.layer.cornerRadius = FRKP(4);
        l.textColor = on ? [UIColor whiteColor] : FRKRGB(0xd8d8d8);
    }
}

- (void)btvRefresh {
    if (!_title) return;
    NSDictionary *p = self.btvPairing;
    if (!p) return;          // BTVPresenter pops us
    NSString *kind = BTVStr(p, @"kind"), *addr = BTVStr(p, @"address");
    NSString *name = BTVStr(p, @"name").length ? BTVStr(p, @"name") : [[BTVBridge shared] nameForAddress:addr];
    NSString *key = [NSString stringWithFormat:@"%@|%@|%@", addr, kind, BTVStr(p, @"code")];
    if ([key isEqualToString:_shownKey]) return;
    _shownKey = key;
    FRKWake();

    _title.text = @"Bluetooth Pairing Request";
    _message.text = [NSString stringWithFormat:@"“%@” wants to pair with this Apple TV.", name];
    _code.text = Spaced(BTVStr(p, @"code"));
    [_spinner stopAnimating];
    if ([kind isEqualToString:@"compare"]) {
        _hint.text = [NSString stringWithFormat:@"Make sure “%@” shows the same code, then choose Pair.", name];
        [self btvSetButtons:@[@"Pair", @"Don't Pair"] actions:@[@"pair-accept", @"pair-reject"]];
    } else if ([kind isEqualToString:@"confirm"]) {
        _hint.text = @"This device has no screen to show a code. Pair only if you are expecting it.";
        [self btvSetButtons:@[@"Pair", @"Don't Pair"] actions:@[@"pair-accept", @"pair-reject"]];
        _focus = 1;          // no code to check: start on the safe choice
        [self btvFocus];
    } else if ([kind isEqualToString:@"passkey"] || [kind isEqualToString:@"pin"]) {
        _hint.text = [NSString stringWithFormat:@"Enter this code on “%@”.", name];
        [self btvSetButtons:@[@"Cancel"] actions:@[@"pair-reject"]];
    } else {   // accepted
        _code.text = @"";
        _hint.text = @"Pairing…";
        [_spinner startAnimating];
        [self btvSetButtons:@[] actions:@[]];
    }
}

- (void)btvRun:(NSString *)command {
    NSString *addr = BTVStr(self.btvPairing, @"address");
    if (_btvDemo) { [self frkPop]; return; }
    [[BTVBridge shared] send:[NSString stringWithFormat:@"%@ %@", command, addr]];
    if ([command isEqualToString:@"pair-reject"]) [self frkPop];
}

- (BOOL)frkKey:(FRKKey)key repeat:(BOOL)isRepeat {
    switch (key) {
        case FRKKeyLeft: if (_focus > 0) { _focus--; [self btvFocus]; } return YES;
        case FRKKeyRight: if (_focus + 1 < (NSInteger)_buttons.count) { _focus++; [self btvFocus]; } return YES;
        case FRKKeySelect:
            if (_focus < (NSInteger)_actions.count) [self btvRun:_actions[_focus]];
            return YES;
        case FRKKeyMenu:
            if (_actions.count) [self btvRun:@"pair-reject"]; else [self frkPop];
            return YES;
        default: return YES;     // a pairing decision should not be skipped by stray keys
    }
}

@end
