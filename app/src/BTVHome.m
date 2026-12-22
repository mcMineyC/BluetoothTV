// BTVHome: the Bluetooth settings screen. Opened from Settings > General > Bluetooth (Substrate hook) or from
// the main-menu icon. Scans for devices only while it is the visible screen (scan lease renewed every 8 s).
// BTVDeviceMenu: one paired device (connect / disconnect / forget).

#import "BTV.h"

@implementation BTVHome {
    NSTimer *_leaseTimer;
    FRKNowPlayingView *_nowPlaying;     // under the icon tile, while the device has a track
    BOOL _visible;
}

- (instancetype)init {
    if ((self = [super init])) self.frkTitle = @"Bluetooth";
    return self;
}

- (void)dealloc { [_leaseTimer invalidate]; }

- (void)frkBuildSide {
    [super frkBuildSide];
    _nowPlaying = [[FRKNowPlayingView alloc] initWithFrame:CGRectMake(FRKP(120), FRKP(524), FRKP(460), FRKP(150))];
    _nowPlaying.frkSource = BTVMediaIdentifier();
    [self.frkRoot addSubview:_nowPlaying];
}

- (void)frkAppear:(BOOL)first {
    _visible = YES;
    [super frkAppear:first];
    [_nowPlaying frkStart];
    [self btvRenewScan];
    [_leaseTimer invalidate];
    _leaseTimer = [NSTimer timerWithTimeInterval:8 target:self selector:@selector(btvRenewScan) userInfo:nil repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:_leaseTimer forMode:NSRunLoopCommonModes];
}

- (void)frkDisappear:(BOOL)final {
    _visible = NO;
    [_nowPlaying frkStop];
    [_leaseTimer invalidate];
    _leaseTimer = nil;
    BTVBridge *b = [BTVBridge shared];
    if (b.running && BTVBool(b.bt, @"scanning")) [b send:@"scan stop"];
    [super frkDisappear:final];
}

- (void)btvRenewScan {
    BTVBridge *b = [BTVBridge shared];
    if (_visible && b.running && BTVBool(b.bt, @"power")) [b send:@"scan start"];
}

- (NSArray *)frkItems {
    BTVBridge *b = [BTVBridge shared];
    NSDictionary *bt = b.bt, *np = b.np;
    __weak BTVHome *weak = self;
    NSMutableArray *items = [NSMutableArray array];
    FRKSettings *prefs = BTVPrefs();
    FRKListItem *autoNP = [FRKListItem key:@"autonp" title:@"Show Now Playing" value:[prefs boolForKey:@"autoNowPlaying"] ? @"Automatically" : @"Manually"
                                     action:^{ [prefs setBool:![prefs boolForKey:@"autoNowPlaying"] forKey:@"autoNowPlaying"]; [weak frkReload]; }];

    if (!b.running) {
        [items addObject:[FRKListItem note:@"The Bluetooth service is not running."]];
        [items addObject:[FRKListItem note:@"Start btsink on the Apple TV (bt.sh btsink-start)."]];
        [items addObject:autoNP];
        return items;
    }

    BOOL power = BTVBool(bt, @"power"), disc = BTVBool(bt, @"discoverable"), code = [BTVStr(bt, @"pairing_mode") isEqualToString:@"code"];
    NSString *name = BTVStr(bt, @"name");
    [items addObject:[FRKListItem key:@"power" title:@"Bluetooth" value:power ? @"On" : @"Off" action:^{
        [[BTVBridge shared] send:power ? @"power off" : @"power on"];
    }]];
    if (power) {
        [items addObject:[FRKListItem key:@"disc" title:@"Discoverable" value:disc ? @"On" : @"Off" action:^{
            [[BTVBridge shared] send:disc ? @"discoverable off" : @"discoverable on"];
        }]];
        [items addObject:[[FRKListItem key:@"name" title:@"Name" value:name action:^{
            FRKKeyboard *k = [[FRKKeyboard alloc] initWithTitle:@"Bluetooth Name" text:name secure:NO done:^(NSString *text) {
                NSString *t = [text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
                if (t.length) [[BTVBridge shared] send:[@"name " stringByAppendingString:t]];
            }];
            [weak frkPush:k];
        }] withChevron]];
        [items addObject:[FRKListItem key:@"code" title:@"Pairing Code" value:code ? @"Required" : @"Not Required" action:^{
            if (!code) { [[BTVBridge shared] send:@"pairing code"]; return; }
            [weak frkPush:[FRKDialog confirmWithTitle:@"Turn Off Pairing Codes?"
                                              message:@"Any device in range could then pair and play audio without approval on this Apple TV."
                                         confirmTitle:@"Turn Off" destructive:YES handler:^(BOOL ok) {
                if (ok) [[BTVBridge shared] send:@"pairing auto"];
            }]];
        }]];
    }
    BOOL connected = BTVBool(np, @"connected");
    NSString *npValue = connected ? [b nameForAddress:BTVStr(np, @"device")] : @"Not Connected";
    [items addObject:[[FRKListItem key:@"np" title:@"Now Playing" value:npValue action:^{
        if (!BTVBool([BTVBridge shared].np, @"connected")) { [weak frkToast:@"No Bluetooth device is connected."]; return; }
        [BTVPresenter showNowPlaying];
    }] withChevron]];
    [items addObject:autoNP];
    if (!power) return items;

    NSDictionary *busy = BTVDictFor(bt, @"busy");
    NSArray *paired = BTVArray(bt, @"paired");
    if (paired.count) [items addObject:[FRKListItem header:@"My Devices" value:nil]];
    for (NSDictionary *d in paired) {
        NSString *addr = BTVStr(d, @"address");
        NSString *title = BTVStr(d, @"name").length ? BTVStr(d, @"name") : addr;
        NSString *value = BTVBool(d, @"connected") ? @"Connected" : @"Not Connected";
        if ([BTVStr(busy, @"address") isEqualToString:addr])
            value = [BTVStr(busy, @"action") isEqualToString:@"pairing"] ? @"Pairing…" : @"Connecting…";
        [items addObject:[[FRKListItem key:[@"dev:" stringByAppendingString:addr] title:title value:value action:^{
            [weak frkPush:[[BTVDeviceMenu alloc] initWithAddress:addr]];
        }] withChevron]];
    }
    BOOL scanning = BTVBool(bt, @"scanning");
    BOOL paused = scanning && BTVBool(bt, @"scan_paused");   // btsink pauses the search while audio plays
    [items addObject:[FRKListItem header:@"Other Devices" value:paused ? @"Paused" : scanning ? @"Searching…" : nil]];
    if (paused) [items addObject:[FRKListItem note:@"Paused while audio plays"]];
    NSArray *found = BTVArray(bt, @"found");
    if (!found.count && !paused) [items addObject:[FRKListItem note:scanning ? @"Looking for devices nearby…" : @"No devices found"]];
    for (NSDictionary *d in found) {
        NSString *addr = BTVStr(d, @"address");
        NSString *title = BTVStr(d, @"name").length ? BTVStr(d, @"name") : [@"Unnamed device " stringByAppendingString:addr];
        NSString *value = [BTVStr(busy, @"address") isEqualToString:addr] ? @"Pairing…" : BTVKindLabel(BTVStr(d, @"kind"));
        [items addObject:[FRKListItem key:[@"found:" stringByAppendingString:addr] title:title value:value action:^{
            BTVBridge *br = [BTVBridge shared];
            if (BTVDictFor(br.bt, @"busy")) { [weak frkToast:@"Wait for the current pairing or connection to finish."]; return; }
            [br send:[@"pair " stringByAppendingString:addr]];
            [weak frkToast:[NSString stringWithFormat:@"Pairing with “%@”…", [br nameForAddress:addr]]];
        }]];
    }
    return items;
}

@end

// ---- one paired device ----------------------------------------------------------

@implementation BTVDeviceMenu {
    NSString *_addr;
}

- (instancetype)initWithAddress:(NSString *)address {
    if ((self = [super init])) {
        _addr = [address copy];
        self.frkTitle = [[BTVBridge shared] nameForAddress:address];
    }
    return self;
}

- (NSDictionary *)btvDevice {
    for (NSDictionary *d in BTVArray([BTVBridge shared].bt, @"paired"))
        if ([BTVStr(d, @"address") isEqualToString:_addr]) return d;
    return nil;
}

- (void)frkReload {
    if ([self frkAlive] && !self.btvDevice) { [self frkPop]; return; }   // forgotten (here or over ssh)
    [super frkReload];
}

- (NSArray *)frkItems {
    NSDictionary *d = self.btvDevice;
    BTVBridge *b = [BTVBridge shared];
    NSString *addr = _addr;
    __weak BTVDeviceMenu *weak = self;
    BOOL busy = [BTVStr(BTVDictFor(b.bt, @"busy"), @"address") isEqualToString:addr];
    NSMutableArray *items = [NSMutableArray array];
    // same key as Connect/Disconnect and selectable, so the focus stays here instead of moving to Forget
    if (busy) [items addObject:[FRKListItem key:@"conn" title:@"Connecting…" value:nil action:nil]];
    else if (BTVBool(d, @"connected"))
        [items addObject:[FRKListItem key:@"conn" title:@"Disconnect" value:nil action:^{ [b send:[@"disconnect " stringByAppendingString:addr]]; }]];
    else
        [items addObject:[FRKListItem key:@"conn" title:@"Connect" value:nil action:^{ [b send:[@"connect " stringByAppendingString:addr]]; }]];
    [items addObject:[FRKListItem key:@"forget" title:@"Forget This Device" value:nil action:^{
        NSString *name = [b nameForAddress:addr];
        [weak frkPush:[FRKDialog confirmWithTitle:[NSString stringWithFormat:@"Forget “%@”?", name]
                                          message:@"It will have to pair again, with a code, before it can play on this Apple TV."
                                     confirmTitle:@"Forget" destructive:YES handler:^(BOOL ok) {
            if (ok) [b send:[@"forget " stringByAppendingString:addr]];
        }]];
    }]];
    [items addObject:[FRKListItem header:@"Details" value:nil]];
    NSString *kind = BTVKindLabel(BTVStr(d, @"kind"));
    [items addObject:[FRKListItem key:@"type" title:@"Type" value:kind.length ? kind : @"Unknown" action:nil]];
    [items addObject:[FRKListItem key:@"addr" title:@"Address" value:addr action:nil]];
    return items;
}

@end
