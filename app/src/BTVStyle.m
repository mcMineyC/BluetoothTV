// Shared bits: app preferences, glyphs (drawn as shapes, see FRKGlyphLayer) and BTVListScreen. The stock
// Settings look itself (theme, focus, sectioned list, page layout) is FRKit's: FRKTheme useSettingsLook, FRKList.

#import "BTV.h"

FRKSettings *BTVPrefs(void) {
    static FRKSettings *s; static dispatch_once_t once;
    dispatch_once(&once, ^{
        s = [[FRKSettings alloc] initWithPath:@"/var/mobile/Library/Preferences/BluetoothTV.plist"];
        [s registerDefaults:@{@"autoNowPlaying": @YES}];
    });
    return s;
}

void BTVWake(void) {
    // _updateActivity: only restarts the idle timer; a saver that is already up needs the dismiss (no-op otherwise)
    @try {
        id m = [BRC(ATVScreenSaverManager) singleton];
        [m _dismissScreenSaver:nil];
        [m _updateActivity:nil];
    }
    @catch (NSException *e) { FRKLog(@"wake: %@", e); }
}

NSString *BTVKindLabel(NSString *kind) {
    if ([kind isEqualToString:@"phone"]) return @"Phone";
    if ([kind isEqualToString:@"computer"]) return @"Computer";
    if ([kind isEqualToString:@"audio"]) return @"Audio";
    if ([kind isEqualToString:@"peripheral"]) return @"Accessory";
    return @"";
}

CAShapeLayer *BTVRuneLayer(CGRect frame, UIColor *color, CGFloat lineWidth) {
    UIBezierPath *p = [UIBezierPath bezierPath];
    [p moveToPoint:CGPointMake(26, 30)];
    [p addLineToPoint:CGPointMake(72, 70)];
    [p addLineToPoint:CGPointMake(50, 90)];
    [p addLineToPoint:CGPointMake(50, 10)];
    [p addLineToPoint:CGPointMake(72, 30)];
    [p addLineToPoint:CGPointMake(26, 70)];
    CAShapeLayer *l = FRKGlyphLayer(frame, p);
    l.fillColor = [UIColor clearColor].CGColor;
    l.strokeColor = color.CGColor;
    l.lineWidth = lineWidth;
    l.lineJoin = kCALineJoinRound;
    l.lineCap = kCALineCapRound;
    return l;
}

CAShapeLayer *BTVPlayLayer(CGRect frame, UIColor *color) {
    UIBezierPath *p = [UIBezierPath bezierPath];
    [p moveToPoint:CGPointMake(18, 8)];
    [p addLineToPoint:CGPointMake(88, 50)];
    [p addLineToPoint:CGPointMake(18, 92)];
    [p closePath];
    CAShapeLayer *l = FRKGlyphLayer(frame, p);
    l.fillColor = color.CGColor;
    return l;
}

CAShapeLayer *BTVPauseLayer(CGRect frame, UIColor *color) {
    UIBezierPath *p = [UIBezierPath bezierPathWithRect:CGRectMake(18, 10, 22, 80)];
    [p appendPath:[UIBezierPath bezierPathWithRect:CGRectMake(60, 10, 22, 80)]];
    CAShapeLayer *l = FRKGlyphLayer(frame, p);
    l.fillColor = color.CGColor;
    return l;
}

// ---- BTVListScreen -----------------------------------------------------------------

@implementation BTVListScreen

- (void)frkBuild {
    [super frkBuild];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(frkReload) name:BTVStateChangedNotification object:nil];
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (void)frkBuildTile:(UIView *)tile {
    [tile.layer addSublayer:BTVRuneLayer(CGRectInset(tile.bounds, FRKP(66), FRKP(66)), FRKRGB(0x0c0c0c), FRKP(10))];
}

- (void)frkAppear:(BOOL)first {
    [[BTVBridge shared] start];
    [super frkAppear:first];
}

@end
