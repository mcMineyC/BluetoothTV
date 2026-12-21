// BTVBridge: reads btsink's state files and writes commands into its FIFO.
// Polling one stat() per file every 0.4 s is cheap and survives either side restarting.

#import "BTV.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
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
    NSTimer *_timer;
    struct timespec _btTime, _npTime;
    BOOL _running;
}

+ (BTVBridge *)shared {
    static BTVBridge *b; static dispatch_once_t once;
    dispatch_once(&once, ^{ b = [[BTVBridge alloc] init]; });
    return b;
}

- (instancetype)init {
    if ((self = [super init])) { _bt = @{}; _np = @{}; }
    return self;
}

- (void)start {
    if (_timer) return;
    [self poll];
    _timer = [NSTimer timerWithTimeInterval:0.4 target:self selector:@selector(poll) userInfo:nil repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:_timer forMode:NSRunLoopCommonModes];
}

static BOOL ReadIfChanged(NSString *path, struct timespec *last, NSDictionary **out) {
    struct stat st;
    if (stat(path.fileSystemRepresentation, &st) != 0) {
        if (last->tv_sec == 0 && last->tv_nsec == 0 && [*out count] == 0) return NO;
        memset(last, 0, sizeof *last);
        *out = @{};
        return YES;
    }
    if (st.st_mtimespec.tv_sec == last->tv_sec && st.st_mtimespec.tv_nsec == last->tv_nsec) return NO;
    NSData *data = [NSData dataWithContentsOfFile:path];
    id obj = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL] : nil;
    if (![obj isKindOfClass:[NSDictionary class]]) return NO;   // half-written: try again next tick
    *last = st.st_mtimespec;
    if ([obj isEqual:*out]) return NO;
    *out = obj;
    return YES;
}

- (void)poll {
    @try {
        NSDictionary *bt = _bt, *np = _np;
        BOOL changed = ReadIfChanged(BTV_DIR @"/bluetooth.json", &_btTime, &bt);
        changed |= ReadIfChanged(BTV_DIR @"/nowplaying.json", &_npTime, &np);
        _bt = bt; _np = np;
        BOOL running = BTVBool(_bt, @"running");
        int pid = (int)BTVNum(_bt, @"pid");
        // a killed daemon cannot mark itself stopped: check that its pid still exists (EPERM = exists, owned by root)
        if (running && pid > 0 && kill(pid, 0) != 0 && errno == ESRCH) running = NO;
        if (running != _running) { _running = running; changed = YES; }
        if (changed) [[NSNotificationCenter defaultCenter] postNotificationName:BTVStateChangedNotification object:self];
    } @catch (NSException *e) {
        FRKLog(@"poll: %@", e);
    }
}

- (BOOL)running { return _running; }

- (BOOL)send:(NSString *)command {
    NSString *line = [command stringByAppendingString:@"\n"];
    const char *bytes = line.UTF8String;
    int fd = open((BTV_DIR @"/btsink.cmd").fileSystemRepresentation, O_WRONLY | O_NONBLOCK);
    if (fd < 0) { FRKLog(@"send '%@': %s", command, strerror(errno)); return NO; }
    ssize_t n = write(fd, bytes, strlen(bytes));
    close(fd);
    FRKLog(@"send '%@' -> %zd", command, n);
    // the daemon answers by rewriting bluetooth.json; look sooner than the next tick
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.15 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{ [self poll]; });
    return n > 0;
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
