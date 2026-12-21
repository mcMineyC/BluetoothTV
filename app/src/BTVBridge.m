// BTVBridge: connects to btsink's socket (/var/mobile/bt/btsink.sock). The daemon pushes its state on every change,
// one JSON line per message: {"topic": "bluetooth"|"nowplaying", "state": {...}}; a new connection gets both first.
// Commands go back over the same socket, one per line. EOF = daemon gone: reconnect every second.

#import "BTV.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

NSString *const BTVStateChangedNotification = @"BTVStateChanged";

NSString *BTVStr(id d, NSString *k) {
    id v = [d isKindOfClass:[NSDictionary class]] ? d[k] : nil;
    if ([v isKindOfClass:[NSString class]]) return v;
    if ([v isKindOfClass:[NSNumber class]]) return [v stringValue];
    return @"";
}
BOOL BTVBool(id d, NSString *k) {
    id v = [d isKindOfClass:[NSDictionary class]] ? d[k] : nil;
    return [v respondsToSelector:@selector(boolValue)] && [v boolValue];
}
double BTVNum(id d, NSString *k) {
    id v = [d isKindOfClass:[NSDictionary class]] ? d[k] : nil;
    return [v respondsToSelector:@selector(doubleValue)] ? [v doubleValue] : 0;
}
NSDictionary *BTVDictFor(id d, NSString *k) {
    id v = [d isKindOfClass:[NSDictionary class]] ? d[k] : nil;
    return [v isKindOfClass:[NSDictionary class]] ? v : nil;
}
NSArray *BTVArray(id d, NSString *k) {
    id v = [d isKindOfClass:[NSDictionary class]] ? d[k] : nil;
    return [v isKindOfClass:[NSArray class]] ? v : @[];
}

@implementation BTVBridge {
    int _fd;
    dispatch_source_t _read;
    NSMutableData *_pending;            // bytes after the last '\n'
    NSTimer *_retry;
    BOOL _started, _running;
}

+ (BTVBridge *)shared {
    static BTVBridge *b; static dispatch_once_t once;
    dispatch_once(&once, ^{ b = [[BTVBridge alloc] init]; });
    return b;
}

- (instancetype)init {
    if ((self = [super init])) { _bt = @{}; _np = @{}; _fd = -1; _pending = [NSMutableData data]; }
    return self;
}

- (void)start {
    if (_started) return;
    _started = YES;
    [self connect];
    _retry = [NSTimer timerWithTimeInterval:1.0 target:self selector:@selector(connect) userInfo:nil repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:_retry forMode:NSRunLoopCommonModes];
}

- (void)connect {
    if (_fd >= 0) return;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    strlcpy(a.sun_path, (BTV_DIR @"/btsink.sock").fileSystemRepresentation, sizeof a.sun_path);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) != 0) { close(fd); return; }   // daemon not up: next tick
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    _fd = fd;
    [_pending setLength:0];
    _read = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)fd, 0, dispatch_get_main_queue());
    __weak BTVBridge *weak = self;
    dispatch_source_set_event_handler(_read, ^{ [weak readAvailable]; });
    dispatch_source_set_cancel_handler(_read, ^{ close(fd); });
    dispatch_resume(_read);
    FRKLog(@"connected to btsink");
}

- (void)disconnect {
    if (_fd < 0) return;
    dispatch_source_cancel(_read);      // closes the fd
    _read = nil;
    _fd = -1;
    _bt = @{}; _np = @{};
    _running = NO;
    FRKLog(@"btsink connection closed");
    [[NSNotificationCenter defaultCenter] postNotificationName:BTVStateChangedNotification object:self];
}

- (void)readAvailable {
    char buf[16384];
    BOOL changed = NO;
    for (;;) {
        ssize_t n = recv(_fd, buf, sizeof buf, 0);
        if (n > 0) { [_pending appendBytes:buf length:(NSUInteger)n]; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) break;
        changed |= [self takeLines];
        [self disconnect];              // EOF or error: the daemon went away
        return;
    }
    if ([self takeLines] || changed)
        [[NSNotificationCenter defaultCenter] postNotificationName:BTVStateChangedNotification object:self];
}

// Applies every complete line; YES if the state changed.
- (BOOL)takeLines {
    BOOL changed = NO;
    const char *bytes = _pending.bytes;
    NSUInteger len = _pending.length, from = 0;
    for (NSUInteger i = 0; i < len; i++) {
        if (bytes[i] != '\n') continue;
        NSData *line = [NSData dataWithBytesNoCopy:(void *)(bytes + from) length:i - from freeWhenDone:NO];
        from = i + 1;
        id msg = [NSJSONSerialization JSONObjectWithData:line options:0 error:NULL];
        NSDictionary *state = BTVDictFor(msg, @"state");
        if (!state) continue;
        NSString *topic = BTVStr(msg, @"topic");
        if ([topic isEqualToString:@"bluetooth"] && ![state isEqual:_bt]) { _bt = state; changed = YES; }
        else if ([topic isEqualToString:@"nowplaying"] && ![state isEqual:_np]) { _np = state; changed = YES; }
    }
    if (from) [_pending replaceBytesInRange:NSMakeRange(0, from) withBytes:NULL length:0];
    BOOL running = _fd >= 0 && BTVBool(_bt, @"running");
    if (running != _running) { _running = running; changed = YES; }
    return changed;
}

- (BOOL)running { return _running; }

- (BOOL)send:(NSString *)command {
    if (_fd < 0) { FRKLog(@"send '%@': not connected", command); return NO; }
    NSData *line = [[command stringByAppendingString:@"\n"] dataUsingEncoding:NSUTF8StringEncoding];
    ssize_t n = send(_fd, line.bytes, line.length, 0);
    FRKLog(@"send '%@' -> %zd", command, n);
    return n == (ssize_t)line.length;   // the answer arrives as a pushed state change
}

- (NSString *)nameForAddress:(NSString *)address {
    if (!address.length) return @"";
    for (NSString *list in @[@"paired", @"found"])
        for (NSDictionary *d in BTVArray(_bt, list))
            if ([BTVStr(d, @"address") caseInsensitiveCompare:address] == NSOrderedSame && BTVStr(d, @"name").length)
                return BTVStr(d, @"name");
    return address;
}

@end
