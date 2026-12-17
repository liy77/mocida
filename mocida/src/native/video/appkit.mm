/* AppKit view hosting Apple's video compositing layer; no SDL, frame copies,
 * child player process, or app-owned refresh timer. */
#import "appkit.h"
#import <AVFoundation/AVFoundation.h>
#import <CoreVideo/CoreVideo.h>
#import <QuartzCore/QuartzCore.h>
#include <math.h>

AVURLAsset *mocida_appkit_video_asset(const char *path) {
    NSString *name = path ? [NSString stringWithUTF8String:path] : nil;
    if (!name.isAbsolutePath) return nil;
    if (![@[@"mp4", @"m4v", @"mov"] containsObject:name.pathExtension.lowercaseString]) return nil;
    NSDictionary *metadata = [NSFileManager.defaultManager attributesOfItemAtPath:name error:NULL];
    if (![metadata[NSFileType] isEqualToString:NSFileTypeRegular] ||
        [metadata[NSFileSize] unsignedLongLongValue] == 0 ||
        [metadata[NSFileSize] unsignedLongLongValue] > (256u << 20)) return nil;
    NSURL *url = [NSURL fileURLWithPath:name isDirectory:NO];
    // Decode metadata and one frame off the UI thread; one outstanding probe
    // keeps hot reload bounded even if a codec or file is unusually slow.
    static dispatch_semaphore_t capacity;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ capacity = dispatch_semaphore_create(1); });
    if (dispatch_semaphore_wait(capacity, DISPATCH_TIME_NOW)) return nil;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block AVURLAsset *verified = nil;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        @autoreleasepool {
            AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url options:nil];
            AVAssetTrack *picture = nil;
            // Local synchronous inspection deliberately runs on a worker. On
            // older SDKs these are the ObjC properties supplied by AVFoundation.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            BOOL local = !asset.hasProtectedContent;
            for (AVAssetTrack *track in asset.tracks) {
                if (!track.selfContained) { local = NO; break; }
                if (!picture && [track.mediaType isEqualToString:AVMediaTypeVideo]) picture = track;
            }
            const CGSize size = picture.naturalSize;
#pragma clang diagnostic pop
            if (local && picture && isfinite(size.width) && isfinite(size.height) &&
                fabs(size.width) >= 1 && fabs(size.width) <= 4096 &&
                fabs(size.height) >= 1 && fabs(size.height) <= 2160) {
                AVAssetReader *reader = [[AVAssetReader alloc] initWithAsset:asset error:NULL];
                AVAssetReaderTrackOutput *output = [[AVAssetReaderTrackOutput alloc]
                    initWithTrack:picture outputSettings:@{
                        (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA)
                    }];
                output.alwaysCopiesSampleData = NO;
                if ([reader canAddOutput:output]) {
                    [reader addOutput:output];
                    if ([reader startReading]) {
                        CMSampleBufferRef sample = [output copyNextSampleBuffer];
                        if (sample) {
                            CVImageBufferRef pixels = CMSampleBufferGetImageBuffer(sample);
                            if (pixels && CVPixelBufferGetWidth(pixels) <= 4096 &&
                                CVPixelBufferGetHeight(pixels) <= 2160) verified = asset;
                            CFRelease(sample);
                        }
                    }
                    [reader cancelReading];
                }
            }
        }
        dispatch_semaphore_signal(capacity);
        dispatch_semaphore_signal(done);
    });
    return dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC)) == 0
        ? verified : nil;
}

@interface MocidaNativeMovie : NSView
- (instancetype)initWithAsset:(AVURLAsset *)asset control:(const UINativeControl *)c
                      autoplay:(BOOL)autoplay;
@end

@implementation MocidaNativeMovie {
    AVPlayer *_player;
    AVPlayerLooper *_looper;
    BOOL _autoplay;
}
- (instancetype)initWithAsset:(AVURLAsset *)asset control:(const UINativeControl *)c
                      autoplay:(BOOL)autoplay {
    self = [super initWithFrame:NSMakeRect(0, 0, c->width, c->height)];
    if (!self) return nil;
    AVPlayerItem *item = [AVPlayerItem playerItemWithAsset:asset];
    if (c->value & UI_NATIVE_VIDEO_REPEAT) {
        AVQueuePlayer *queue = [AVQueuePlayer queuePlayerWithItems:@[]];
        _looper = [AVPlayerLooper playerLooperWithPlayer:queue templateItem:item];
        if (!_looper) return nil;
        _player = queue;
    } else {
        _player = [AVPlayer playerWithPlayerItem:item];
    }
    if (!_player) return nil;
    _player.volume = c->maximum / 1000.0f;
    _player.muted = !!(c->value & UI_NATIVE_VIDEO_MUTED);
    _autoplay = autoplay && (c->value & UI_NATIVE_VIDEO_AUTOPLAY);
    AVPlayerLayer *movie = [AVPlayerLayer playerLayerWithPlayer:_player];
    movie.videoGravity = c->imageFit == UI_NATIVE_FIT_COVER ? AVLayerVideoGravityResizeAspectFill
                       : c->imageFit == UI_NATIVE_FIT_STRETCH ? AVLayerVideoGravityResize
                                                             : AVLayerVideoGravityResizeAspect;
    movie.backgroundColor = NSColor.blackColor.CGColor;
    movie.cornerRadius = c->minimum;
    movie.masksToBounds = YES;
    self.layer = movie;
    self.wantsLayer = YES;
    self.accessibilityElement = YES;
    self.accessibilityRole = NSAccessibilityImageRole;
    self.accessibilityLabel = @"Video";
    return self;
}
- (NSView *)hitTest:(NSPoint)point { (void)point; return nil; }
- (void)viewWillMoveToWindow:(NSWindow *)newWindow {
    if (self.window) {
        [NSNotificationCenter.defaultCenter removeObserver:self name:nil object:self.window];
        [_player pause];
    }
    [super viewWillMoveToWindow:newWindow];
}
- (void)viewDidMoveToWindow {
    [super viewDidMoveToWindow];
    if (!self.window || !_autoplay) return;
    NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
    [nc addObserver:self selector:@selector(pauseMovie:) name:NSWindowDidMiniaturizeNotification object:self.window];
    [nc addObserver:self selector:@selector(pauseMovie:) name:NSWindowWillCloseNotification object:self.window];
    [nc addObserver:self selector:@selector(resumeMovie:) name:NSWindowDidDeminiaturizeNotification object:self.window];
    [_player play];
}
- (void)dealloc {
    [NSNotificationCenter.defaultCenter removeObserver:self];
    [_player pause];
    [_looper disableLooping];
}
- (void)pauseMovie:(NSNotification *)note { (void)note; [_player pause]; }
- (void)resumeMovie:(NSNotification *)note { (void)note; if (_autoplay) [_player play]; }
- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.layer.frame = CGRectMake(0, 0, size.width, size.height);
    [CATransaction commit];
}
@end

NSView *mocida_appkit_video_new(AVURLAsset *asset, const UINativeControl *c, BOOL autoplay) {
    return asset ? [[MocidaNativeMovie alloc] initWithAsset:asset control:c autoplay:autoplay] : nil;
}
