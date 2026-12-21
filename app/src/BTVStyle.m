// Look and shared views: the black and white theme, glyphs drawn as shapes (the system font in
// AppleTV.app has no usable symbol glyphs), app preferences, and BTVList (sectioned list).

#import "BTV.h"

FRKSettings *BTVPrefs(void) {
    static FRKSettings *s; static dispatch_once_t once;
    dispatch_once(&once, ^{
        s = [[FRKSettings alloc] initWithPath:@"/var/mobile/Library/Preferences/BluetoothTV.plist"];
        [s registerDefaults:@{@"autoNowPlaying": @YES}];
    });
    return s;
}

void BTVApplyTheme(void) {
    // Stock Settings (Apple TV Software 7.x): black, white text, focus = dark fill + white outline.
    // FRKit's own screens (keyboard, dialogs) fill the focused item with the accent: a dark grey here,
    // and FRKDialog adds its white focus border, which is close to the stock look.
    FRKTheme *t = [FRKTheme shared];
    t.background = [UIColor blackColor];
    t.card = FRKRGB(0x1c1c1e);
    t.accent = FRKRGB(0x3a3a3c);
    t.text = [UIColor whiteColor];
    t.dim = FRKRGB(0x8e8e93);
}

void BTVStyleFocus(UIView *v, BOOL on) {
    v.layer.backgroundColor = (on ? FRKRGB(0x262626) : [UIColor clearColor]).CGColor;
    v.layer.borderColor = [UIColor whiteColor].CGColor;
    v.layer.borderWidth = on ? MAX(1, FRKP(1.5)) : 0;
    v.layer.cornerRadius = FRKP(2);
    v.layer.shadowColor = [UIColor whiteColor].CGColor;
    v.layer.shadowRadius = FRKP(6);
    v.layer.shadowOpacity = on ? 0.45f : 0;
    v.layer.shadowOffset = CGSizeZero;
}

void BTVWake(void) {
    @try { [[BRC(ATVScreenSaverManager) singleton] _updateActivity:nil]; }
    @catch (NSException *e) { FRKLog(@"wake: %@", e); }
}

NSString *BTVKindLabel(NSString *kind) {
    if ([kind isEqualToString:@"phone"]) return @"Phone";
    if ([kind isEqualToString:@"computer"]) return @"Computer";
    if ([kind isEqualToString:@"audio"]) return @"Audio";
    if ([kind isEqualToString:@"peripheral"]) return @"Accessory";
    return @"";
}

static CAShapeLayer *ShapeIn(CGRect frame, UIBezierPath *unitPath) {
    // unitPath is drawn in a 100 x 100 box; scale it into frame, centered, aspect fit
    CGFloat s = MIN(frame.size.width, frame.size.height) / 100.0;
    CGAffineTransform tr = CGAffineTransformMakeTranslation((frame.size.width - 100 * s) / 2, (frame.size.height - 100 * s) / 2);
    tr = CGAffineTransformScale(tr, s, s);
    [unitPath applyTransform:tr];
    CAShapeLayer *l = [CAShapeLayer layer];
    l.frame = frame;
    l.path = unitPath.CGPath;
    return l;
}

CAShapeLayer *BTVRuneLayer(CGRect frame, UIColor *color, CGFloat lineWidth) {
    UIBezierPath *p = [UIBezierPath bezierPath];
    [p moveToPoint:CGPointMake(26, 30)];
    [p addLineToPoint:CGPointMake(72, 70)];
    [p addLineToPoint:CGPointMake(50, 90)];
    [p addLineToPoint:CGPointMake(50, 10)];
    [p addLineToPoint:CGPointMake(72, 30)];
    [p addLineToPoint:CGPointMake(26, 70)];
    CAShapeLayer *l = ShapeIn(frame, p);
    l.fillColor = [UIColor clearColor].CGColor;
    l.strokeColor = color.CGColor;
    l.lineWidth = lineWidth;
    l.lineJoin = kCALineJoinRound;
    l.lineCap = kCALineCapRound;
    return l;
}

static CAShapeLayer *ChevronLayer(CGRect frame, UIColor *color) {
    UIBezierPath *p = [UIBezierPath bezierPath];
    [p moveToPoint:CGPointMake(30, 8)];
    [p addLineToPoint:CGPointMake(70, 50)];
    [p addLineToPoint:CGPointMake(30, 92)];
    CAShapeLayer *l = ShapeIn(frame, p);
    l.fillColor = [UIColor clearColor].CGColor;
    l.strokeColor = color.CGColor;
    l.lineWidth = MAX(1.5, FRKP(2));
    l.lineCap = kCALineCapRound;
    l.lineJoin = kCALineJoinRound;
    return l;
}

CAShapeLayer *BTVPlayLayer(CGRect frame, UIColor *color) {
    UIBezierPath *p = [UIBezierPath bezierPath];
    [p moveToPoint:CGPointMake(18, 8)];
    [p addLineToPoint:CGPointMake(88, 50)];
    [p addLineToPoint:CGPointMake(18, 92)];
    [p closePath];
    CAShapeLayer *l = ShapeIn(frame, p);
    l.fillColor = color.CGColor;
    return l;
}

CAShapeLayer *BTVPauseLayer(CGRect frame, UIColor *color) {
    UIBezierPath *p = [UIBezierPath bezierPathWithRect:CGRectMake(18, 10, 22, 80)];
    [p appendPath:[UIBezierPath bezierPathWithRect:CGRectMake(60, 10, 22, 80)]];
    CAShapeLayer *l = ShapeIn(frame, p);
    l.fillColor = color.CGColor;
    return l;
}

// ---- BTVItem / BTVList ----------------------------------------------------------
// Metrics measured on the stock Settings > General screen (1080p screenshot / 1.5 = 720p design points):
// rows 53 apart, text 31 in from the left, ">" 35 in from the right, title 40 pt light.

#define ROW_TEXT      FRKRGB(0xd8d8d8)
#define ROW_VALUE     FRKRGB(0x9a9a9a)

@implementation BTVItem
+ (BTVItem *)header:(NSString *)title value:(NSString *)value {
    BTVItem *i = [[BTVItem alloc] init];
    i.title = title; i.value = value ?: @""; i.header = YES; i.key = [@"header:" stringByAppendingString:title];
    return i;
}
+ (BTVItem *)note:(NSString *)title {
    BTVItem *i = [[BTVItem alloc] init];
    i.title = title; i.value = @""; i.inert = YES; i.key = [@"note:" stringByAppendingString:title];
    return i;
}
+ (BTVItem *)key:(NSString *)key title:(NSString *)title value:(NSString *)value action:(void (^)(void))action {
    BTVItem *i = [[BTVItem alloc] init];
    i.key = key; i.title = title ?: @""; i.value = value ?: @""; i.action = action;
    return i;
}
- (BTVItem *)withChevron { _chevron = YES; return self; }
- (BOOL)focusable { return !_header && !_inert; }
@end

@implementation BTVList {
    UIView *_content, *_highlight;
    NSMutableArray *_views;       // one UIView per item
    NSMutableArray *_tops;        // NSNumber y of each item
    NSInteger _index;
    CGFloat _rowH, _headH;
}

- (instancetype)initWithFrame:(CGRect)frame {
    if ((self = [super initWithFrame:frame])) {
        self.clipsToBounds = YES;
        _rowH = FRKP(53); _headH = FRKP(50);
        _content = [[UIView alloc] initWithFrame:self.bounds];
        [self addSubview:_content];
        _highlight = [[UIView alloc] initWithFrame:CGRectZero];
        BTVStyleFocus(_highlight, YES);
        [_content addSubview:_highlight];
        _views = [NSMutableArray array];
        _tops = [NSMutableArray array];
        _index = -1;
    }
    return self;
}

- (BTVItem *)focusedItem { return _index >= 0 && _index < (NSInteger)_items.count ? _items[_index] : nil; }

- (void)setItems:(NSArray *)items {
    NSString *keep = self.focusedItem.key;
    NSInteger oldIndex = _index;
    _items = [items copy];
    for (UIView *v in _views) [v removeFromSuperview];
    [_views removeAllObjects];
    [_tops removeAllObjects];
    CGFloat w = self.bounds.size.width, pad = FRKP(10), y = pad, inset = FRKP(31);
    for (BTVItem *item in _items) {
        CGFloat h = item.header ? _headH : _rowH;
        UIView *row = [[UIView alloc] initWithFrame:CGRectMake(0, y, w, h)];
        CGFloat right = w - inset;
        if (item.chevron) {
            CGFloat cw = FRKP(14), ch = FRKP(22);
            CAShapeLayer *chev = ChevronLayer(CGRectMake(w - FRKP(35) - cw / 2, (h - ch) / 2, cw, ch), ROW_VALUE);
            chev.name = @"chevron";
            [row.layer addSublayer:chev];
            right = w - FRKP(35) - cw;
        }
        NSString *value = item.value ?: @"";
        UIFont *vf = item.header ? FRKFont(15) : FRKFont(19);
        CGFloat vw = value.length ? MIN(w * 0.5, [value sizeWithAttributes:@{NSFontAttributeName: vf}].width + FRKP(4)) : 0;
        UILabel *t = FRKLabel(item.header ? FRKBoldFont(15) : FRKFont(25), item.header || item.inert ? FRKColorDim : ROW_TEXT, 1);
        t.text = item.header ? item.title.uppercaseString : item.title;
        t.tag = 1;
        CGFloat ty = item.header ? h - FRKP(28) : 0, th = item.header ? FRKP(24) : h;
        t.frame = CGRectMake(inset, ty, right - inset - vw - (vw ? FRKP(12) : 0), th);
        [row addSubview:t];
        if (vw) {
            UILabel *v = FRKLabel(vf, item.header ? FRKColorDim : ROW_VALUE, 1);
            v.text = value;
            v.textAlignment = NSTextAlignmentRight;
            v.tag = 2;
            v.frame = CGRectMake(right - vw, ty, vw, th);
            [row addSubview:v];
        }
        [_content addSubview:row];
        [_views addObject:row];
        [_tops addObject:@(y)];
        y += h;
    }
    _content.frame = CGRectMake(0, _content.frame.origin.y, w, MAX(y + pad, self.bounds.size.height));
    [_content bringSubviewToFront:_highlight];
    _highlight.layer.zPosition = -1;
    // focus: same key if it is still there, else the nearest focusable row to the old position
    _index = -1;
    for (NSUInteger i = 0; keep && i < _items.count; i++)
        if ([[_items[i] key] isEqualToString:keep] && [_items[i] focusable]) { _index = i; break; }
    if (_index < 0) {
        NSInteger start = MAX(0, MIN(oldIndex, (NSInteger)_items.count - 1));
        for (NSInteger d = 0; d < (NSInteger)_items.count && _index < 0; d++) {
            if (start + d < (NSInteger)_items.count && [_items[start + d] focusable]) _index = start + d;
            else if (start - d >= 0 && [_items[start - d] focusable]) _index = start - d;
        }
    }
    [self layoutFocus:NO];
}

- (void)move:(NSInteger)delta {
    NSInteger i = _index;
    while (YES) {
        i += delta;
        if (i < 0 || i >= (NSInteger)_items.count) return;
        if ([_items[i] focusable]) break;
    }
    _index = i;
    [self layoutFocus:YES];
}

- (void)focusKey:(NSString *)key {
    for (NSUInteger i = 0; i < _items.count; i++)
        if ([[_items[i] key] isEqualToString:key] && [_items[i] focusable]) { _index = i; [self layoutFocus:NO]; return; }
}

- (void)layoutFocus:(BOOL)animated {
    _highlight.hidden = _index < 0;
    for (NSUInteger i = 0; i < _views.count; i++) {
        BTVItem *item = _items[i];
        BOOL on = (NSInteger)i == _index;
        UIView *row = _views[i];
        UILabel *t = (UILabel *)[row viewWithTag:1], *v = (UILabel *)[row viewWithTag:2];
        if (!item.header && !item.inert) t.textColor = on ? [UIColor whiteColor] : ROW_TEXT;
        if (!item.header) v.textColor = on ? FRKRGB(0xc8c8c8) : ROW_VALUE;
        for (CALayer *l in row.layer.sublayers)
            if ([l.name isEqualToString:@"chevron"]) ((CAShapeLayer *)l).strokeColor = (on ? [UIColor whiteColor] : ROW_VALUE).CGColor;
    }
    if (_index < 0) return;
    CGFloat y = [_tops[_index] doubleValue], h = self.bounds.size.height, total = _content.frame.size.height;
    CGFloat off = -_content.frame.origin.y, pad = FRKP(10);
    // keep one row of context above and below the focus; show a section header above its first row
    CGFloat above = _index > 0 && [_items[_index - 1] header] ? _headH + pad : _rowH;
    if (y - above < off) off = y - above;
    if (y + 2 * _rowH > off + h) off = y + 2 * _rowH - h;
    off = MAX(0, MIN(off, MAX(0, total - h)));
    void (^apply)(void) = ^{
        self->_content.frame = CGRectMake(0, -off, self.bounds.size.width, total);
        self->_highlight.frame = CGRectMake(FRKP(4), y - FRKP(1.5), self.bounds.size.width - FRKP(8), self->_rowH + FRKP(3));
    };
    if (animated) [UIView animateWithDuration:0.12 delay:0 options:UIViewAnimationOptionBeginFromCurrentState animations:apply completion:nil];
    else apply();
}

@end

// ---- BTVListScreen -----------------------------------------------------------------

@implementation BTVListScreen {
    BTVList *_list;
    UILabel *_titleLabel;
}

- (void)frkBuild {
    [super frkBuild];
    CGSize s = self.frkRoot.bounds.size;
    // icon tile: 257 pt rounded square centered at (350, 360), dark glyph, as on the stock screens
    CGFloat tw = FRKP(257);
    UIView *tile = [[UIView alloc] initWithFrame:CGRectMake(FRKP(350) - tw / 2, s.height / 2 - tw / 2, tw, tw)];
    tile.backgroundColor = FRKRGB(0x262626);
    tile.layer.cornerRadius = FRKP(54);
    [tile.layer addSublayer:BTVRuneLayer(CGRectInset(tile.bounds, FRKP(66), FRKP(66)), FRKRGB(0x0c0c0c), FRKP(10))];
    [self.frkRoot addSubview:tile];

    CGFloat lx = FRKP(672), lw = FRKP(553);
    _titleLabel = FRKLabel(FRKLightFont(40), FRKColorText, 1);
    _titleLabel.textAlignment = NSTextAlignmentCenter;
    _titleLabel.text = _btvTitle;
    _titleLabel.frame = CGRectMake(lx, FRKP(32), lw, FRKP(56));
    [self.frkRoot addSubview:_titleLabel];
    _list = [[BTVList alloc] initWithFrame:CGRectMake(lx, FRKP(84), lw, s.height - FRKP(100))];
    [self.frkRoot addSubview:_list];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(btvReload) name:BTVStateChangedNotification object:nil];
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (BTVList *)btvList { return _list; }

- (void)setBtvTitle:(NSString *)title { _btvTitle = [title copy]; _titleLabel.text = title; }

- (NSArray *)btvItems { return @[]; }

- (void)btvReload {
    if (!_list) return;
    @try { _list.items = [self btvItems]; } @catch (NSException *e) { FRKLog(@"%@ reload: %@", [self class], e); }
}

- (void)frkAppear:(BOOL)first {
    [super frkAppear:first];
    [[BTVBridge shared] start];
    [self btvReload];
}

- (BOOL)frkKey:(FRKKey)key repeat:(BOOL)isRepeat {
    switch (key) {
        case FRKKeyUp: [_list move:-1]; return YES;
        case FRKKeyDown: [_list move:1]; return YES;
        case FRKKeySelect: {
            BTVItem *item = _list.focusedItem;
            if (item.action) item.action();
            return YES;
        }
        default: return [super frkKey:key repeat:isRepeat];
    }
}

@end
