// BTVNowPlaying: what the Bluetooth source is playing (AVRCP metadata from nowplaying.json).
// Remote: Play/Pause or Select = play/pause, Left/Rewind = previous, Right/Forward = next,
// Up/Down = volume (AVRCP absolute volume, the phone's slider follows), Menu = close.
// Sources without metadata (a Mac sends none, S6) show "Bluetooth Audio" and the device name.

#import "BTV.h"

@implementation BTVNowPlaying {
    UIView *_art;
    UIImageView *_artImage;
    NSString *_artPath;
    double _artStamp;
    UILabel *_source, *_titleLabel, *_artist, *_album, *_elapsed, *_remaining, *_state, *_volLabel;
    UIView *_track, *_fill, *_statusIcon, *_volBox, *_volFill;
    CAShapeLayer *_iconLayer;
    NSString *_iconKind;
    NSTimer *_tick;
    NSString *_optimistic;          // status shown right after a key press, until the source confirms
    double _optimisticAt;
    double _volHideAt;
}

- (void)frkBuild {
    [super frkBuild];
    CGSize s = self.frkRoot.bounds.size;
    CGFloat artW = FRKP(360), artX = FRKP(110), artY = (s.height - artW) / 2 - FRKP(20);
    _art = [[UIView alloc] initWithFrame:CGRectMake(artX, artY, artW, artW)];
    _art.backgroundColor = FRKRGB(0x1c1c1e);
    _art.layer.cornerRadius = FRKP(10);
    _art.clipsToBounds = YES;
    [_art.layer addSublayer:BTVRuneLayer(CGRectInset(_art.bounds, FRKP(110), FRKP(110)), FRKRGB(0x48484a), FRKP(8))];
    _artImage = [[UIImageView alloc] initWithFrame:_art.bounds];
    _artImage.contentMode = UIViewContentModeScaleAspectFill;
    _artImage.hidden = YES;
    [_art addSubview:_artImage];
    [self.frkRoot addSubview:_art];

    CGFloat x = artX + artW + FRKP(60), w = s.width - x - FRKP(110), y = artY + FRKP(10);
    _source = FRKLabel(FRKBoldFont(16), FRKColorDim, 1);
    _source.frame = CGRectMake(x, y, w, FRKP(22));
    [self.frkRoot addSubview:_source];
    _titleLabel = FRKLabel(FRKLightFont(46), FRKColorText, 2);
    _titleLabel.frame = CGRectMake(x, y + FRKP(34), w, FRKP(116));
    [self.frkRoot addSubview:_titleLabel];
    _artist = FRKLabel(FRKFont(28), FRKRGB(0xd1d1d6), 1);
    [self.frkRoot addSubview:_artist];
    _album = FRKLabel(FRKFont(22), FRKColorDim, 1);
    [self.frkRoot addSubview:_album];

    CGFloat by = artY + artW - FRKP(60);
    _statusIcon = [[UIView alloc] initWithFrame:CGRectMake(x, by - FRKP(56), FRKP(26), FRKP(26))];
    [self.frkRoot addSubview:_statusIcon];
    _state = FRKLabel(FRKFont(20), FRKColorDim, 1);
    _state.frame = CGRectMake(x + FRKP(40), by - FRKP(58), w - FRKP(40), FRKP(30));
    [self.frkRoot addSubview:_state];
    _track = [[UIView alloc] initWithFrame:CGRectMake(x, by, w, FRKP(6))];
    _track.backgroundColor = FRKRGB(0x3a3a3c);
    _track.layer.cornerRadius = FRKP(3);
    _track.clipsToBounds = YES;
    [self.frkRoot addSubview:_track];
    _fill = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 0, FRKP(6))];
    _fill.backgroundColor = [UIColor whiteColor];
    [_track addSubview:_fill];
    _elapsed = FRKLabel(FRKFont(18), FRKColorDim, 1);
    _elapsed.frame = CGRectMake(x, by + FRKP(16), FRKP(120), FRKP(24));
    [self.frkRoot addSubview:_elapsed];
    _remaining = FRKLabel(FRKFont(18), FRKColorDim, 1);
    _remaining.textAlignment = NSTextAlignmentRight;
    _remaining.frame = CGRectMake(x + w - FRKP(120), by + FRKP(16), FRKP(120), FRKP(24));
    [self.frkRoot addSubview:_remaining];

    // volume overlay, bottom right, shown for 2 s after Up/Down
    _volBox = [[UIView alloc] initWithFrame:CGRectMake(s.width - FRKP(390), s.height - FRKP(110), FRKP(300), FRKP(56))];
    _volBox.backgroundColor = FRKRGB(0x1c1c1e);
    _volBox.layer.cornerRadius = FRKP(10);
    _volBox.alpha = 0;
    _volLabel = FRKLabel(FRKFont(18), FRKColorText, 1);
    _volLabel.text = @"Volume";
    _volLabel.frame = CGRectMake(FRKP(18), 0, FRKP(80), FRKP(56));
    [_volBox addSubview:_volLabel];
    UIView *vt = [[UIView alloc] initWithFrame:CGRectMake(FRKP(100), FRKP(25), FRKP(180), FRKP(6))];
    vt.backgroundColor = FRKRGB(0x3a3a3c);
    vt.layer.cornerRadius = FRKP(3);
    vt.clipsToBounds = YES;
    _volFill = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 0, FRKP(6))];
    _volFill.backgroundColor = [UIColor whiteColor];
    [vt addSubview:_volFill];
    [_volBox addSubview:vt];
    [self.frkRoot addSubview:_volBox];

    UILabel *hint = FRKLabel(FRKFont(16), FRKRGB(0x636366), 1);
    hint.textAlignment = NSTextAlignmentCenter;
    hint.text = @"Play/Pause: Play or Pause      Left/Right: Previous/Next      Up/Down: Volume";
    hint.frame = CGRectMake(0, s.height - FRKP(48), s.width, FRKP(22));
    [self.frkRoot addSubview:hint];

    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(btvRefresh) name:BTVStateChangedNotification object:nil];
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [_tick invalidate];
}

- (void)frkAppear:(BOOL)first {
    [super frkAppear:first];
    [[BTVBridge shared] start];
    [self btvRefresh];
    [_tick invalidate];
    _tick = [NSTimer timerWithTimeInterval:0.5 target:self selector:@selector(btvRefresh) userInfo:nil repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:_tick forMode:NSRunLoopCommonModes];
}

- (void)frkDisappear:(BOOL)final {
    [_tick invalidate];
    _tick = nil;
    [super frkDisappear:final];
}

static NSString *Clock(double ms) {
    long t = (long)MAX(0, ms / 1000.0 + 0.5);
    if (t >= 3600) return [NSString stringWithFormat:@"%ld:%02ld:%02ld", t / 3600, (t / 60) % 60, t % 60];
    return [NSString stringWithFormat:@"%ld:%02ld", t / 60, t % 60];
}

- (NSString *)btvStatus {
    NSString *s = BTVStr([BTVBridge shared].np, @"status");
    if (_optimistic && [NSDate date].timeIntervalSince1970 - _optimisticAt < 3 && ![s isEqualToString:_optimistic]) return _optimistic;
    _optimistic = nil;
    return s;
}

- (void)btvSetIcon:(NSString *)kind {
    if ([kind isEqualToString:_iconKind]) return;
    _iconKind = kind;
    [_iconLayer removeFromSuperlayer];
    _iconLayer = [kind isEqualToString:@"pause"] ? BTVPauseLayer(_statusIcon.bounds, FRKColorDim) : BTVPlayLayer(_statusIcon.bounds, FRKColorDim);
    [_statusIcon.layer addSublayer:_iconLayer];
}

- (void)btvRefresh {
    if (!_titleLabel) return;
    BTVBridge *b = [BTVBridge shared];
    NSDictionary *np = b.np;
    BOOL connected = BTVBool(np, @"connected");
    NSString *device = [b nameForAddress:BTVStr(np, @"device")];
    NSString *title = BTVStr(np, @"title"), *artist = BTVStr(np, @"artist"), *album = BTVStr(np, @"album");
    if (!connected) { title = @"Not Connected"; artist = @""; album = @""; device = @""; }
    else if (!title.length) { title = @"Bluetooth Audio"; if (!artist.length) artist = device; }

    _source.text = connected && device.length ? [NSString stringWithFormat:@"PLAYING FROM %@", device.uppercaseString] : @"BLUETOOTH";
    if (![_titleLabel.text isEqualToString:title]) _titleLabel.text = title;
    // size the title to its text (one or two lines) so the artist line sits right under it
    CGRect tf = _titleLabel.frame;
    CGSize fit = [_titleLabel sizeThatFits:CGSizeMake(tf.size.width, CGFLOAT_MAX)];
    tf.size.height = MIN(FRKP(116), ceil(fit.height));
    _titleLabel.frame = tf;
    CGFloat ty = tf.origin.y + tf.size.height + FRKP(8);
    _artist.text = artist;
    _artist.frame = CGRectMake(tf.origin.x, ty, tf.size.width, FRKP(36));
    _album.text = album;
    _album.frame = CGRectMake(tf.origin.x, ty + FRKP(42), tf.size.width, FRKP(30));

    NSString *status = [self btvStatus];
    BOOL playing = [status isEqualToString:@"playing"];
    [self btvSetIcon:playing ? @"play" : @"pause"];
    _statusIcon.hidden = !connected;
    NSString *stateText = playing ? @"Playing" : [status isEqualToString:@"paused"] ? @"Paused"
                        : [status isEqualToString:@"stopped"] ? @"Stopped" : connected ? @"Connected" : @"";
    NSInteger track = (NSInteger)BTVNum(np, @"track"), total = (NSInteger)BTVNum(np, @"total_tracks");
    if (track > 0 && total > 0) stateText = [stateText stringByAppendingFormat:@"  ·  Track %ld of %ld", (long)track, (long)total];
    _state.text = stateText;

    double length = BTVNum(np, @"length_ms"), pos = BTVNum(np, @"position_ms");
    if (playing && BTVNum(np, @"position_at") > 0) pos += ([NSDate date].timeIntervalSince1970 - BTVNum(np, @"position_at")) * 1000.0;
    BOOL showBar = connected && length > 0;
    _track.hidden = _elapsed.hidden = _remaining.hidden = !showBar;
    if (showBar) {
        pos = MIN(MAX(pos, 0), length);
        _fill.frame = CGRectMake(0, 0, floor(_track.bounds.size.width * pos / length), _track.bounds.size.height);
        _elapsed.text = Clock(pos);
        _remaining.text = [@"-" stringByAppendingString:Clock(length - pos)];
    }

    // artwork: btsink writes the image path (cover art, S6); every image has a new path
    NSString *art = BTVStr(np, @"artwork");
    double stamp = BTVNum(np, @"updated_at");
    if (art.length && (![art isEqualToString:_artPath] || (stamp != _artStamp && [art isEqualToString:_artPath] && _artImage.hidden))) {
        UIImage *img = [UIImage imageWithContentsOfFile:art];
        _artImage.image = img;
        _artImage.hidden = img == nil;
        _artPath = art;
        _artStamp = stamp;
    } else if (!art.length && _artPath) {
        _artPath = nil;
        _artImage.image = nil;
        _artImage.hidden = YES;
    }

    if (_volBox.alpha > 0 && [NSDate date].timeIntervalSince1970 > _volHideAt)
        [UIView animateWithDuration:0.3 animations:^{ self->_volBox.alpha = 0; }];
}

- (void)btvVolume:(int)delta {
    BTVBridge *b = [BTVBridge shared];
    int v = (int)BTVNum(b.np, @"volume") + delta;
    v = MAX(0, MIN(127, v));
    [b send:[NSString stringWithFormat:@"vol %d", v]];
    _volFill.frame = CGRectMake(0, 0, floor(_volFill.superview.bounds.size.width * v / 127.0), _volFill.bounds.size.height);
    _volBox.alpha = 1;
    _volHideAt = [NSDate date].timeIntervalSince1970 + 2;
}

- (BOOL)frkWantsRepeat:(FRKKey)key { return key == FRKKeyUp || key == FRKKeyDown; }

- (BOOL)frkKey:(FRKKey)key repeat:(BOOL)isRepeat {
    BTVBridge *b = [BTVBridge shared];
    switch (key) {
        case FRKKeyPlayPause:
        case FRKKeySelect: {
            BOOL playing = [[self btvStatus] isEqualToString:@"playing"];
            [b send:playing ? @"pause" : @"play"];
            _optimistic = playing ? @"paused" : @"playing";
            _optimisticAt = [NSDate date].timeIntervalSince1970;
            [self btvRefresh];
            return YES;
        }
        case FRKKeyRight: case FRKKeyFwd: if (!isRepeat) [b send:@"next"]; return YES;
        case FRKKeyLeft: case FRKKeyRew: if (!isRepeat) [b send:@"prev"]; return YES;
        case FRKKeyUp: [self btvVolume:8]; return YES;
        case FRKKeyDown: [self btvVolume:-8]; return YES;
        case FRKKeyMenu:
            if (self.btvOnUserClose) self.btvOnUserClose();
            [self frkPop];
            return YES;
        default: return [super frkKey:key repeat:isRepeat];
    }
}

@end
