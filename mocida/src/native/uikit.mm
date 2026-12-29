/* UIKit host for the native control ABI, on iPhone and iPad. Controls, text editing, the
 * keyboard and accessibility are the system's; no SDL.
 *
 * The content area is the safe area above the keyboard, so a view never has to know about
 * the notch. A top-level rectangle as wide as the content also covers what is above or below it
 * when it touches that edge, and a top-level scroll that touches one shows its document there
 * while it moves, so bars of glass can float over it. Pictures may change while a view runs, and so may the document height of a scroll. An
 * image with value 1 is a button: it reports a tap like one, and "system:NAME" is an SF
 * Symbol in textColor. A picture with a textColor shows its shape in it. Rectangles, mouse areas and materials also go inside a scroll. A
 * mouse area with a minimum shows the touch in a shape with that corner radius. A scroll
 * whose maximum is not 0 starts at the end and stays there while the document grows, unless
 * the person has moved away; another maximum takes it to the end again. */
#import <UIKit/UIKit.h>
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>

#include "platform.h"
#include "uikit_host.h"
#include "assets_posix.h"
#include <math.h>
#include <atomic>
#include <vector>

/* ---- assets */

static NSString *nativeString(const char *text) {
    return (text ? [NSString stringWithUTF8String:text] : nil) ?: @"";
}

static NSData *readAsset(const char *path, size_t limit, BOOL font) {
    size_t bytes = 0;
    FILE *file = mocida_asset_open(path, limit, &bytes);
    if (!file) return nil;
    const int type = mocida_asset_type(file);
    NSMutableData *data = nil;
    if (font ? type == MOCIDA_ASSET_FONT : type == MOCIDA_ASSET_PNG || type == MOCIDA_ASSET_JPEG) {
        data = [NSMutableData dataWithLength:bytes];
        if (fread(data.mutableBytes, 1, bytes, file) != bytes) data = nil;
    }
    fclose(file);
    return data;
}

static BOOL imageDimensions(NSData *data, int32_t *width, int32_t *height) {
    CGImageSourceRef source = CGImageSourceCreateWithData((__bridge CFDataRef)data, NULL);
    if (!source) return NO;
    NSDictionary *properties = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(source, 0, NULL));
    CFRelease(source);
    const int64_t w = [properties[(__bridge NSString *)kCGImagePropertyPixelWidth] longLongValue];
    const int64_t h = [properties[(__bridge NSString *)kCGImagePropertyPixelHeight] longLongValue];
    if (w < 1 || h < 1 || w > MOCIDA_IMAGE_MAX_SIDE || h > MOCIDA_IMAGE_MAX_SIDE ||
        w * h > MOCIDA_IMAGE_MAX_PIXELS) return NO;
    *width = (int32_t)w;
    *height = (int32_t)h;
    return YES;
}

// Animation frames inside the signed bundle are immutable. Cache a successful
// validation and its image together so the view check and paint share the read.
// Downloaded media and paths outside the bundle still go through readAsset.
@interface MocidaBundleImage : NSObject
@property(nonatomic, strong) UIImage *image;
@property(nonatomic) int32_t width;
@property(nonatomic) int32_t height;
@end
@implementation MocidaBundleImage
@end

static MocidaBundleImage *checkedImage(const char *path) {
    static NSCache<NSString *, MocidaBundleImage *> *images;
    static NSString *prefix, *resolvedPrefix;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        images = [NSCache new];
        images.countLimit = 128;
        images.totalCostLimit = 24 * 1024 * 1024;
        prefix = [NSBundle.mainBundle.bundlePath stringByAppendingString:@"/"];
        resolvedPrefix = [NSBundle.mainBundle.bundlePath.stringByResolvingSymlinksInPath stringByAppendingString:@"/"];
    });
    NSString *key = nativeString(path);
    BOOL bundled = [key hasPrefix:prefix] && ![key containsString:@"/../"];
    if (bundled) {
        MocidaBundleImage *cached = [images objectForKey:key];
        if (cached) return cached;
    }
    NSData *data = readAsset(path, MOCIDA_IMAGE_MAX_BYTES, NO);
    int32_t width = 0, height = 0;
    if (!data || !imageDimensions(data, &width, &height)) return nil;
    UIImage *image = [UIImage imageWithData:data];
    if (!image) return nil;
    MocidaBundleImage *result = [MocidaBundleImage new];
    result.image = image;
    result.width = width;
    result.height = height;
    NSUInteger cost = (NSUInteger)width * height * 4 + data.length;
    if (bundled && cost <= 1024 * 1024 &&
        [key.stringByResolvingSymlinksInPath hasPrefix:resolvedPrefix]) {
        [images setObject:result forKey:key cost:cost];
    }
    return result;
}

static NSString *symbolName(const char *path) {
    return path && !strncmp(path, "system:", 7) ? nativeString(path + 7) : nil;
}

static CGFontRef loadFont(const char *path) CF_RETURNS_RETAINED;
static CGFontRef loadFont(const char *path) {
    NSData *data = readAsset(path, MOCIDA_FONT_MAX_BYTES, YES);
    if (!data) return NULL;
    CGDataProviderRef provider = CGDataProviderCreateWithCFData((__bridge CFDataRef)data);
    CGFontRef font = provider ? CGFontCreateWithDataProvider(provider) : NULL;
    if (provider) CGDataProviderRelease(provider);
    return font;
}

extern "C" int mocida_native_image_size(const char *path, int32_t *width, int32_t *height) {
    @autoreleasepool {
        MocidaBundleImage *checked = checkedImage(path);
        if (!checked) return 0;
        *width = checked.width;
        *height = checked.height;
        return 1;
    }
}

/* Kinds that this host does not have yet. The rest of the view would be useless without
 * them, so the whole view is refused. */
static BOOL supported(const UINativeView *view) {
    for (int i = 0; i < view->count; ++i) {
        switch (view->controls[i].kind) {
            case UI_NATIVE_CANVAS:
            case UI_NATIVE_SURFACE:
            case UI_NATIVE_GESTURE:
            case UI_NATIVE_FILE_DROP:
            case UI_NATIVE_VIDEO:
            case UI_NATIVE_WEBVIEW:
                return NO;
        }
    }
    return YES;
}

extern "C" int mocida_native_check_assets(const UINativeView *view) {
    @autoreleasepool {
        if (!supported(view)) return 0;
        for (int i = 0; i < view->fontCount; ++i) {
            CGFontRef font = loadFont(view->fonts[i].path);
            if (!font) return 0;
            CGFontRelease(font);
        }
        int64_t left = MOCIDA_IMAGE_TOTAL_PIXELS;
        for (int i = 0; i < view->count; ++i) {
            if (view->controls[i].kind != UI_NATIVE_IMAGE) continue;
            if (NSString *symbol = symbolName(view->controls[i].assetPath)) {
                if (![UIImage systemImageNamed:symbol]) return 0;
                continue;
            }
            MocidaBundleImage *checked = checkedImage(view->controls[i].assetPath);
            if (!checked) return 0;
            left -= (int64_t)checked.width * checked.height;
            if (left < 0) return 0;
        }
        return 1;
    }
}

static UIColor *rgbColor(uint32_t rgb) {
    return [UIColor colorWithRed:((rgb >> 16) & 255) / 255.0 green:((rgb >> 8) & 255) / 255.0
                            blue:(rgb & 255) / 255.0 alpha:1];
}

static UIColor *argbColor(uint32_t argb) {
    return [rgbColor(argb) colorWithAlphaComponent:(argb >> 24) / 255.0];
}

/* ---- text */

/* custom is a font of the view, already at its size, or nil. */
static UIFont *controlFont(const UINativeControl *c, CGFloat standard, UIFont *custom) {
    const CGFloat size = c->fontSize ? c->fontSize : standard;
    UIFont *font = custom;
    if (!font && c->fontFamily) font = [UIFont fontWithName:nativeString(c->fontFamily) size:size];
    if (!font) font = [UIFont systemFontOfSize:size weight:c->bold ? UIFontWeightSemibold : UIFontWeightRegular];
    UIFontDescriptorSymbolicTraits traits = font.fontDescriptor.symbolicTraits;
    if (c->italic) traits |= UIFontDescriptorTraitItalic;
    if (c->bold && c->fontFamily) traits |= UIFontDescriptorTraitBold;
    if (traits != font.fontDescriptor.symbolicTraits) {
        UIFontDescriptor *styled = [font.fontDescriptor fontDescriptorWithSymbolicTraits:traits];
        if (styled) font = [UIFont fontWithDescriptor:styled size:size];
    }
    return font;
}

static UIFont *withTraits(UIFont *font, UIFontDescriptorSymbolicTraits traits) {
    UIFontDescriptor *styled = [font.fontDescriptor fontDescriptorWithSymbolicTraits:font.fontDescriptor.symbolicTraits | traits];
    return styled ? [UIFont fontWithDescriptor:styled size:font.pointSize] : font;
}

/* The marks inside one line: bold, italic, code, strikethrough and links. */
static NSMutableAttributedString *inlineMarkdown(NSString *line, UIFont *font, UIColor *color) {
    NSAttributedStringMarkdownParsingOptions *options = [[NSAttributedStringMarkdownParsingOptions alloc] init];
    options.interpretedSyntax = NSAttributedStringMarkdownInterpretedSyntaxInlineOnlyPreservingWhitespace;
    options.failurePolicy = NSAttributedStringMarkdownParsingFailureReturnPartiallyParsedIfPossible;
    NSAttributedString *parsed = [[NSAttributedString alloc] initWithMarkdownString:line options:options baseURL:nil error:nil];
    if (!parsed) parsed = [[NSAttributedString alloc] initWithString:line];
    NSMutableAttributedString *out = [[NSMutableAttributedString alloc] initWithString:parsed.string attributes:@{
        NSFontAttributeName: font, NSForegroundColorAttributeName: color }];
    [parsed enumerateAttributesInRange:NSMakeRange(0, parsed.length) options:0
                            usingBlock:^(NSDictionary<NSAttributedStringKey, id> *found, NSRange range, BOOL *stop) {
        (void)stop;
        const NSUInteger intent = [found[NSInlinePresentationIntentAttributeName] unsignedIntegerValue];
        UIFont *styled = font;
        if (intent & NSInlinePresentationIntentCode)
            styled = [UIFont monospacedSystemFontOfSize:font.pointSize * 0.92 weight:UIFontWeightRegular];
        if (intent & NSInlinePresentationIntentStronglyEmphasized) styled = withTraits(styled, UIFontDescriptorTraitBold);
        if (intent & NSInlinePresentationIntentEmphasized) styled = withTraits(styled, UIFontDescriptorTraitItalic);
        if (styled != font) [out addAttribute:NSFontAttributeName value:styled range:range];
        if (intent & NSInlinePresentationIntentCode)
            [out addAttribute:NSBackgroundColorAttributeName value:[color colorWithAlphaComponent:0.12] range:range];
        if (intent & NSInlinePresentationIntentStrikethrough)
            [out addAttribute:NSStrikethroughStyleAttributeName value:@(NSUnderlineStyleSingle) range:range];
        if (found[NSLinkAttributeName])
            [out addAttribute:NSUnderlineStyleAttributeName value:@(NSUnderlineStyleSingle) range:range];
    }];
    return out;
}

/* Digits and a dot before a space: 0, or how long they are. */
static NSUInteger numberMark(NSString *line) {
    NSUInteger i = 0;
    while (i < line.length && i < 4 && [line characterAtIndex:i] >= '0' && [line characterAtIndex:i] <= '9') ++i;
    return i && i + 1 < line.length && [line characterAtIndex:i] == '.' && [line characterAtIndex:i + 1] == ' ' ? i + 1 : 0;
}

static NSAttributedString *markdownText(NSString *text, UIFont *font, UIColor *color) {
    NSMutableAttributedString *out = [[NSMutableAttributedString alloc] init];
    NSArray<NSString *> *lines = [text componentsSeparatedByString:@"\n"];
    for (NSUInteger i = 0; i < lines.count; ++i) {
        NSString *line = lines[i];
        NSUInteger spaces = 0;
        while (spaces < line.length && [line characterAtIndex:spaces] == ' ') ++spaces;
        line = [line substringFromIndex:spaces];
        NSMutableParagraphStyle *style = [[NSMutableParagraphStyle alloc] init];
        style.lineSpacing = font.pointSize * 0.2;
        style.lineBreakMode = NSLineBreakByWordWrapping;
        NSUInteger level = 0;
        while (level < line.length && level < 6 && [line characterAtIndex:level] == '#') ++level;
        if (level && (level >= line.length || [line characterAtIndex:level] != ' ')) level = 0;
        NSString *mark = nil;
        UIFont *used = font;
        if (level) {
            line = [line substringFromIndex:level + 1];
            used = [UIFont systemFontOfSize:font.pointSize * (level == 1 ? 1.35 : level == 2 ? 1.2 : 1.05)
                                     weight:UIFontWeightSemibold];
            style.paragraphSpacingBefore = i ? font.pointSize * 0.4 : 0;
        } else if ([line hasPrefix:@"- "] || [line hasPrefix:@"* "] || [line hasPrefix:@"+ "]) {
            mark = @"\u2022";
            line = [line substringFromIndex:2];
        } else if (const NSUInteger digits = numberMark(line)) {
            mark = [line substringToIndex:digits];
            line = [line substringFromIndex:digits + 1];
        }
        NSMutableAttributedString *shown = inlineMarkdown(line, used, color);
        if (mark) {
            const CGFloat left = MIN(spaces, 12u) * font.pointSize * 0.4;
            const CGFloat indent = left + font.pointSize * (mark.length > 2 ? 1.9 : 1.35);
            style.firstLineHeadIndent = left;
            style.headIndent = indent;
            style.tabStops = @[ [[NSTextTab alloc] initWithTextAlignment:NSTextAlignmentLeft location:indent options:@{}] ];
            style.paragraphSpacing = font.pointSize * 0.2;
            [shown insertAttributedString:[[NSAttributedString alloc] initWithString:[mark stringByAppendingString:@"\t"]
                attributes:@{ NSFontAttributeName: used, NSForegroundColorAttributeName: color }] atIndex:0];
        }
        if (i + 1 < lines.count)
            [shown appendAttributedString:[[NSAttributedString alloc] initWithString:@"\n" attributes:@{ NSFontAttributeName: used }]];
        [shown addAttribute:NSParagraphStyleAttributeName value:style range:NSMakeRange(0, shown.length)];
        [out appendAttributedString:shown];
    }
    return out;
}

extern "C" void mocida_uikit_measure(const UINativeControl *c, int32_t width, int32_t *across, int32_t *down) {
    @autoreleasepool {
        const BOOL edits = c->kind == UI_NATIVE_TEXTAREA || c->kind == UI_NATIVE_INPUT;
        UIFont *font = controlFont(c, edits ? 16 : UI_APPEARANCE_LABEL_SIZE, nil);
        NSString *text = nativeString(c->text);
        /* A long list is measured again for each word that is added to its end. */
        static NSCache<NSString *, NSValue *> *measured;
        static dispatch_once_t once;
        dispatch_once(&once, ^{
            measured = [[NSCache alloc] init];
            measured.countLimit = 2000;
        });
        NSString *key = [NSString stringWithFormat:@"%d %d %d %d %d %d %@ %@", c->kind, c->value, c->fontSize, c->bold,
                                                   c->italic, width, nativeString(c->fontFamily), text];
        NSValue *known = [measured objectForKey:key];
        if (known) {
            *across = (int32_t)known.CGSizeValue.width;
            *down = (int32_t)known.CGSizeValue.height;
            return;
        }
        /* An empty line, also the last one, is as tall as the others. */
        if (!text.length || [text hasSuffix:@"\n"]) text = [text stringByAppendingString:@" "];
        NSAttributedString *shown = c->kind == UI_NATIVE_TEXT && (c->value & UI_NATIVE_TEXT_MARKDOWN)
            ? markdownText(text, font, UIColor.blackColor)
            : [[NSAttributedString alloc] initWithString:text attributes:@{ NSFontAttributeName: font }];
        const CGSize size = [shown boundingRectWithSize:CGSizeMake(width, 1e6)
            options:NSStringDrawingUsesLineFragmentOrigin | NSStringDrawingUsesFontLeading context:nil].size;
        *across = MIN(width, (int32_t)ceil(size.width) + 1);
        *down = (int32_t)ceil(size.height) + 1;
        [measured setObject:[NSValue valueWithCGSize:CGSizeMake(*across, *down)] forKey:key];
    }
}

/* ---- control views */

/* UILabel centers a paragraph; the other hosts start it at the top. */
@interface MocidaLabel : UILabel
/* The Markdown that it shows, and how. */
@property(nonatomic, copy) NSString *source;
@property(nonatomic, strong) UIFont *sourceFont;
@property(nonatomic, strong) UIColor *sourceColor;
@end
@implementation MocidaLabel
- (void)drawTextInRect:(CGRect)rect {
    if (self.numberOfLines != 1)
        rect.size.height = MIN(rect.size.height, [self textRectForBounds:rect limitedToNumberOfLines:0].size.height);
    [super drawTextInRect:rect];
}
@end

@interface MocidaFill : UIView
- (void)applyControl:(const UINativeControl *)control;
@end
@implementation MocidaFill
+ (Class)layerClass { return [CAGradientLayer class]; }
- (void)applyControl:(const UINativeControl *)c {
    CAGradientLayer *layer = (CAGradientLayer *)self.layer;
    const uint32_t second = c->imageFit > UI_NATIVE_FILL_SOLID ? (uint32_t)c->value : c->textColor;
    layer.colors = @[(id)argbColor(c->textColor).CGColor, (id)argbColor(second).CGColor];
    layer.type = c->imageFit == UI_NATIVE_FILL_RADIAL ? kCAGradientLayerRadial
               : c->imageFit == UI_NATIVE_FILL_CONIC ? kCAGradientLayerConic : kCAGradientLayerAxial;
    CGPoint from = CGPointMake(0.5, 0), to = CGPointMake(0.5, 1);
    switch (c->imageFit) {
        case UI_NATIVE_FILL_HORIZONTAL: from = CGPointMake(0, 0.5); to = CGPointMake(1, 0.5); break;
        case UI_NATIVE_FILL_DIAGONAL: from = CGPointMake(0, 0); to = CGPointMake(1, 1); break;
        case UI_NATIVE_FILL_DIAGONAL_ALT: from = CGPointMake(1, 0); to = CGPointMake(0, 1); break;
        case UI_NATIVE_FILL_RADIAL: from = CGPointMake(0.5, 0.5); to = CGPointMake(1, 1); break;
        case UI_NATIVE_FILL_CONIC: from = CGPointMake(0.5, 0.5); to = CGPointMake(0.5, 0); break;
    }
    layer.startPoint = from;
    layer.endPoint = to;
    layer.cornerRadius = MIN(c->minimum, MIN(c->width, c->height) / 2.0);
    layer.cornerCurve = kCACornerCurveContinuous;
    layer.borderWidth = c->imageFit ? c->maximum / 16.0 : 0;
    layer.borderColor = argbColor((uint32_t)c->bold).CGColor;
}
@end

/* A light that turns along the inside of the edge, as the phone does for its own assistant. */
@interface MocidaGlow : UIView
@property(nonatomic) CGFloat depth, radius;
@end
@implementation MocidaGlow {
    CAGradientLayer *_colors;
    CALayer *_edge;
    CGSize _size;
}
- (instancetype)initWithFrame:(CGRect)frame {
    if (!(self = [super initWithFrame:frame])) return nil;
    self.userInteractionEnabled = NO;
    self.clipsToBounds = YES;
    _colors = [CAGradientLayer layer];
    _colors.type = kCAGradientLayerConic;
    _colors.startPoint = CGPointMake(0.5, 0.5);
    _colors.endPoint = CGPointMake(0.5, 0);
    NSMutableArray *stops = [NSMutableArray array];
    for (NSNumber *color in @[ @0xFF4C62FFu, @0xFF9E5CFAu, @0xFFFA5C9Eu, @0xFFFF9E52u, @0xFF3DCCF5u, @0xFF4C62FFu ])
        [stops addObject:(id)argbColor(color.unsignedIntValue).CGColor];
    _colors.colors = stops;
    _edge = [CALayer layer];
    CALayer *holder = [CALayer layer]; /* the colors turn under a mask that does not */
    [holder addSublayer:_colors];
    holder.mask = _edge;
    [self.layer addSublayer:holder];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(turn)
                                               name:UIApplicationWillEnterForegroundNotification object:nil];
    return self;
}
- (void)layoutSubviews {
    [super layoutSubviews];
    const CGSize size = self.bounds.size;
    if (CGSizeEqualToSize(size, _size)) return;
    _size = size;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    const CGFloat side = hypot(size.width, size.height);
    _colors.superlayer.frame = self.bounds;
    _edge.frame = self.bounds;
    _colors.bounds = CGRectMake(0, 0, side, side);
    _colors.position = CGPointMake(size.width / 2, size.height / 2);
    /* Strokes over one another, each wider and fainter, fade like a blur without its cost. */
    _edge.sublayers = nil;
    UIBezierPath *path = [UIBezierPath bezierPathWithRoundedRect:self.bounds cornerRadius:self.radius];
    enum { STROKES = 14 };
    for (int i = 1; i <= STROKES; ++i) {
        CAShapeLayer *stroke = [CAShapeLayer layer];
        stroke.path = path.CGPath;
        stroke.fillColor = nil;
        stroke.strokeColor = [UIColor colorWithWhite:0 alpha:i == 1 ? 0.9 : 0.13].CGColor;
        stroke.lineWidth = 2 * self.depth * i / STROKES;
        [_edge addSublayer:stroke];
    }
    [CATransaction commit];
}
- (void)didMoveToWindow {
    [super didMoveToWindow];
    [self turn];
}
/* iOS drops the animations of an app that leaves the screen. */
- (void)turn {
    [_colors removeAllAnimations];
    [self.layer removeAllAnimations];
    if (!self.window || UIAccessibilityIsReduceMotionEnabled()) return;
    CABasicAnimation *turn = [CABasicAnimation animationWithKeyPath:@"transform.rotation.z"];
    turn.toValue = @(2 * M_PI);
    turn.duration = 5;
    turn.repeatCount = HUGE_VALF;
    [_colors addAnimation:turn forKey:@"turn"];
    CABasicAnimation *breathe = [CABasicAnimation animationWithKeyPath:@"opacity"];
    breathe.fromValue = @0.72;
    breathe.toValue = @1;
    breathe.duration = 1.4;
    breathe.autoreverses = YES;
    breathe.repeatCount = HUGE_VALF;
    breathe.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut];
    [self.layer addAnimation:breathe forKey:@"breathe"];
}
@end

/* A progress as a ring. */
@interface MocidaRing : UIView
- (void)show:(CGFloat)part color:(UIColor *)color;
@end
@implementation MocidaRing {
    CAShapeLayer *_track, *_arc;
    CGFloat _part;
}
- (instancetype)initWithFrame:(CGRect)frame {
    if (!(self = [super initWithFrame:frame])) return nil;
    self.userInteractionEnabled = NO;
    _track = [CAShapeLayer layer];
    _arc = [CAShapeLayer layer];
    for (CAShapeLayer *layer in @[ _track, _arc ]) {
        layer.fillColor = nil;
        layer.lineCap = kCALineCapRound;
        [self.layer addSublayer:layer];
    }
    self.isAccessibilityElement = YES;
    return self;
}
- (void)layoutSubviews {
    [super layoutSubviews];
    const CGFloat side = self.bounds.size.width, line = MAX(2, side / 8);
    UIBezierPath *circle = [UIBezierPath bezierPathWithArcCenter:CGPointMake(side / 2, side / 2) radius:(side - line) / 2
                                                      startAngle:-M_PI_2 endAngle:3 * M_PI_2 clockwise:YES];
    for (CAShapeLayer *layer in @[ _track, _arc ]) {
        layer.path = circle.CGPath;
        layer.lineWidth = line;
    }
}
- (void)show:(CGFloat)part color:(UIColor *)color {
    _track.strokeColor = [color colorWithAlphaComponent:0.22].CGColor;
    _arc.strokeColor = color.CGColor;
    _arc.strokeEnd = part;
    /* A round end would show even with nothing done. */
    _arc.hidden = part <= 0;
    self.accessibilityValue = [NSString stringWithFormat:@"%d%%", (int)lround(part * 100)];
}
@end

@interface MocidaImage : UIView
@property(nonatomic, strong) UIImage *image;
@property(nonatomic, strong) UIColor *tint; /* of a symbol, or of a picture shown as one color */
@property(nonatomic, copy) NSString *path;
@property(nonatomic) int32_t fit;
@property(nonatomic) BOOL symbol;
@end
@implementation MocidaImage
- (void)drawRect:(CGRect)dirty {
    (void)dirty;
    const CGSize size = self.bounds.size;
    if (!self.image || size.width <= 0 || size.height <= 0) return;
    if (self.symbol && self.tint) {
        UIImage *symbol = [[self.image imageByApplyingSymbolConfiguration:
            [UIImageSymbolConfiguration configurationWithPointSize:size.height weight:UIImageSymbolWeightMedium]]
            imageWithTintColor:self.tint renderingMode:UIImageRenderingModeAlwaysOriginal];
        const CGFloat scale = MIN(size.width / symbol.size.width, size.height / symbol.size.height);
        const CGFloat w = symbol.size.width * scale, h = symbol.size.height * scale;
        [symbol drawInRect:CGRectMake((size.width - w) / 2, (size.height - h) / 2, w, h)];
        return;
    }
    const MocidaAssetRect r = mocida_asset_rect(self.fit, size.width, size.height,
        self.image.size.width * self.image.scale, self.image.size.height * self.image.scale);
    UIImage *shown = self.tint ? [self.image imageWithTintColor:self.tint renderingMode:UIImageRenderingModeAlwaysOriginal]
                              : self.image;
    [shown drawInRect:CGRectMake(r.x, r.y, r.width, r.height)];
}
@end

/* A label with the system switch at its right. */
@interface MocidaSwitch : UIView
@property(nonatomic, strong) UILabel *label;
@property(nonatomic, strong) UISwitch *control;
@end
@implementation MocidaSwitch
- (instancetype)initWithFrame:(CGRect)frame {
    if ((self = [super initWithFrame:frame])) {
        _label = [[UILabel alloc] init];
        _label.isAccessibilityElement = NO;
        _control = [[UISwitch alloc] init];
        [self addSubview:_label];
        [self addSubview:_control];
    }
    return self;
}
- (void)layoutSubviews {
    [super layoutSubviews];
    const CGSize size = self.bounds.size, box = self.control.intrinsicContentSize;
    self.control.frame = CGRectMake(size.width - box.width, (size.height - box.height) / 2, box.width, box.height);
    self.label.frame = CGRectMake(0, 0, MAX(0, size.width - box.width - 12), size.height);
}
@end

@interface MocidaField : UITextField
@end
@implementation MocidaField
- (CGRect)textRectForBounds:(CGRect)bounds { return CGRectInset(bounds, UI_APPEARANCE_INPUT_INSET, 0); }
- (CGRect)editingRectForBounds:(CGRect)bounds { return [self textRectForBounds:bounds]; }
- (CGRect)placeholderRectForBounds:(CGRect)bounds { return [self textRectForBounds:bounds]; }
@end

/* UITextView has no placeholder. */
@interface MocidaTextView : UITextView
@property(nonatomic, strong) UILabel *hint;
@end
@implementation MocidaTextView
- (void)layoutSubviews {
    [super layoutSubviews];
    const UIEdgeInsets edge = self.textContainerInset;
    const CGFloat side = self.textContainer.lineFragmentPadding;
    self.hint.frame = CGRectMake(edge.left + side, edge.top,
        MAX(0, self.bounds.size.width - edge.left - edge.right - 2 * side), ceil(self.hint.font.lineHeight));
}
@end

/* A drag that starts on a button or a row scrolls what it is in. */
@interface MocidaScroll : UIScrollView
@property(nonatomic) int32_t followed;
@end
@implementation MocidaScroll
- (BOOL)touchesShouldCancelInContentView:(UIView *)view {
    return ![view isKindOfClass:[UISlider class]] && ![view isKindOfClass:[UISwitch class]];
}
- (CGFloat)end {
    const UIEdgeInsets edge = self.contentInset;
    return MAX(-edge.top, self.contentSize.height + edge.bottom - self.bounds.size.height);
}
/* outside is how much of the frame lies around the content area. */
- (void)place:(CGRect)frame outside:(UIEdgeInsets)outside document:(CGSize)document follow:(int32_t)follow {
    const BOOL atEnd = !self.tracking && !self.decelerating && self.contentOffset.y >= [self end] - 48;
    const BOOL atStart = self.contentOffset.y <= 0.5 - self.contentInset.top;
    if (!CGRectEqualToRect(self.frame, frame)) self.frame = frame;
    if (!CGSizeEqualToSize(self.contentSize, document)) self.contentSize = document;
    if (!UIEdgeInsetsEqualToEdgeInsets(self.contentInset, outside)) {
        self.contentInset = outside;
        if (atStart) self.contentOffset = CGPointMake(self.contentOffset.x, -outside.top);
    }
    if (follow && (follow != self.followed || atEnd) && fabs(self.contentOffset.y - [self end]) > 0.5)
        self.contentOffset = CGPointMake(self.contentOffset.x, [self end]);
    self.followed = follow;
}
@end

/* Shows the touch, like a row of a system list. */
@interface MocidaArea : UIControl
@property(nonatomic) CGFloat radius;
@property(nonatomic, strong) UIColor *touch;
@end
@implementation MocidaArea
- (void)setHighlighted:(BOOL)highlighted {
    [super setHighlighted:highlighted];
    UIColor *color = highlighted && self.radius > 0 ? self.touch : UIColor.clearColor;
    self.layer.cornerRadius = MIN(self.radius, MIN(self.bounds.size.width, self.bounds.size.height) / 2);
    self.layer.cornerCurve = kCACornerCurveContinuous;
    [UIView animateWithDuration:highlighted ? 0 : 0.25 animations:^{ self.backgroundColor = color; }];
}
@end

/* ---- one running view */

/* What a system control cannot change after it is made. */
struct Made {
    int32_t kind, parent, a, b;
    bool operator==(const Made &o) const { return kind == o.kind && parent == o.parent && a == o.a && b == o.b; }
};

static Made described(const UINativeView *view, const UINativeContainerInfo *info, int i) {
    const UINativeControl *c = &view->controls[i];
    Made made = { c->kind, info ? info[i].parent : -1, 0, 0 };
    switch (c->kind) {
        case UI_NATIVE_TEXT: made.a = c->value & UI_NATIVE_TEXT_WORD_WRAP; break;
        case UI_NATIVE_INPUT: made.a = c->value; made.b = c->maximum; break;
        case UI_NATIVE_IMAGE: made.a = c->value == 1; break;
        case UI_NATIVE_PROGRESS: made.a = c->width == c->height; break;
        case UI_NATIVE_RECTANGLE: made.a = c->imageFit == UI_NATIVE_FILL_GLOW; break;
        case UI_NATIVE_SLIDER: made.a = c->minimum; made.b = c->maximum; break;
        case UI_NATIVE_SPINNER: made.a = c->width > 28; break;
        case UI_NATIVE_MATERIAL_REGION: made.a = c->value; break;
    }
    return made;
}

/* For the next change; main thread. */
static int32_t nextAnimation;
extern "C" void mocida_uikit_animate(int32_t milliseconds) { nextAnimation = milliseconds; }

@interface MocidaScreen : UIView <UITextFieldDelegate, UITextViewDelegate, UIGestureRecognizerDelegate>
- (instancetype)initWithView:(const UINativeView *)view info:(const UINativeContainerInfo *)info
                        done:(void (*)(void *, int))done context:(void *)context;
- (void)start;
- (void)renew:(const UINativeView *)view info:(const UINativeContainerInfo *)info;
- (void)poll;
- (void)detach;
@end

@implementation MocidaScreen {
    UINativeView _view;
    const UINativeContainerInfo *_info;
    void (*_done)(void *, int);
    void *_context;
    NSArray<UIView *> *_views;
    std::vector<Made> _made;
    std::vector<bool> _fresh; /* made since the last sync */
    NSMutableDictionary<NSString *, id> *_fonts;
    UIAppearancePalette _palette;
    UIView *_shade;
    CGSize _size;
    BOOL _over, _started;
}

- (instancetype)initWithView:(const UINativeView *)view info:(const UINativeContainerInfo *)info
                        done:(void (*)(void *, int))done context:(void *)context {
    if (!(self = [super initWithFrame:CGRectZero])) return nil;
    _view = *view;
    _info = info;
    _done = done;
    _context = context;
    _fonts = [NSMutableDictionary dictionary];
    for (int i = 0; i < view->fontCount; ++i) {
        CGFontRef font = loadFont(view->fonts[i].path);
        if (font) _fonts[nativeString(view->fonts[i].family)] = CFBridgingRelease(font);
    }
    [self build];
    UITapGestureRecognizer *tap = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(tapped)];
    tap.cancelsTouchesInView = NO;
    tap.delegate = self;
    [self addGestureRecognizer:tap];
    return self;
}

/* Makes the controls that _view describes and keeps the ones that are already there. */
- (void)build {
    _palette = UIAppearance_GetPalette((_view.flags & UI_NATIVE_DARK) != 0);
    NSArray<UIView *> *old = _views;
    const std::vector<Made> was = std::move(_made);
    _made.clear();
    _fresh.assign(_view.count, true);
    for (int i = 0; i < _view.count; ++i) {
        const Made now = described(&_view, _info, i);
        _made.push_back(now);
        _fresh[i] = !(i < (int)was.size() && was[i] == now && (now.parent < 0 || !_fresh[now.parent]));
    }
    UIView *shade = _shade;
    _shade = nil;
    for (int i = 0; i < (int)old.count; ++i) {
        if (i < _view.count && !_fresh[i]) {
            if (was[i].kind == UI_NATIVE_DIALOG) _shade = shade;
        } else if (UIView *gone = old[i]; nextAnimation && was[i].parent < 0 && was[i].kind != UI_NATIVE_DIALOG) {
            gone.userInteractionEnabled = NO;
            [UIView animateWithDuration:nextAnimation / 1000.0 animations:^{ gone.alpha = 0; }
                             completion:^(BOOL done) {
                (void)done;
                [gone removeFromSuperview];
            }];
        } else {
            [gone removeFromSuperview];
        }
    }
    if (shade && !_shade) [shade removeFromSuperview];
    /* The controls of a parent are its first subviews, in the order of the view. */
    std::vector<NSInteger> next(_view.count + 1, 0);
    NSMutableArray<UIView *> *views = [NSMutableArray arrayWithCapacity:_view.count];
    _views = views;
    for (int i = 0; i < _view.count; ++i) {
        const int parent = _made[i].parent;
        const BOOL dialog = _made[i].kind == UI_NATIVE_DIALOG;
        const NSInteger place = dialog ? 0 : next[parent + 1]++;
        if (!_fresh[i]) {
            [views addObject:old[i]];
            continue;
        }
        UIView *made = [self make:i];
        made.tag = i;
        [views addObject:made];
        if (dialog) {
            _shade = [[UIView alloc] init];
            _shade.backgroundColor = [UIColor colorWithWhite:0 alpha:0.45];
            _shade.accessibilityViewIsModal = YES;
            [_shade addSubview:made];
        } else {
            [parent < 0 ? self : views[parent] insertSubview:made atIndex:place];
        }
    }
    if (_shade) [self addSubview:_shade];
}

- (void)renew:(const UINativeView *)view info:(const UINativeContainerInfo *)info {
    /* Another theme colors controls as they are made. */
    if (view->flags != _view.flags || view->material != _view.material) _made.clear();
    _view = *view;
    _info = info;
    [self build];
    [self sync];
    [self poll];
}

/* A touch anywhere but in a text control puts the keyboard away. */
- (void)tapped { [self endEditing:YES]; }
- (BOOL)gestureRecognizer:(UIGestureRecognizer *)recognizer shouldReceiveTouch:(UITouch *)touch {
    (void)recognizer;
    for (UIView *v = touch.view; v && v != self; v = v.superview)
        if ([v conformsToProtocol:@protocol(UITextInput)]) return NO;
    return YES;
}

- (void)detach {
    _over = YES;
    [self endEditing:YES];
    [self removeFromSuperview];
}

- (void)finish:(int)result {
    if (_over) return;
    _over = YES;
    [self endEditing:YES];
    if (_done) _done(_context, result);
}

- (void)emit:(NSInteger)index value:(int32_t)value text:(const char *)text {
    if (_over || !_started) return;
    if (mocida_native_hidden_popup(&_view, _info, (int)index)) return;
    if (_view.onEvent && _view.onEvent(_view.userData, (int32_t)index, value, text)) {
        [self finish:UI_NATIVE_COMPLETE];
        return;
    }
    [self sync];
}

- (void)start {
    _started = YES;
    [self setNeedsLayout];
    [self layoutIfNeeded];
    [self poll];
}

- (void)poll {
    if (_over || !_view.onPoll) return;
    const int answer = _view.onPoll(_view.userData);
    if (answer == UI_NATIVE_SIGNAL_REDRAW || answer == UI_NATIVE_CANVAS_REDRAW) [self sync];
    else if (answer) [self finish:UI_NATIVE_COMPLETE];
}

- (void)layoutSubviews {
    [super layoutSubviews];
    const CGSize size = self.bounds.size;
    if (_over || !_started || size.width < 1 || size.height < 1) return;
    if (!CGSizeEqualToSize(size, _size)) {
        _size = size;
        if (_view.onLayout) _view.onLayout(_view.userData, (int32_t)size.width, (int32_t)size.height);
    }
    [self sync];
}

- (UIFont *)fontFor:(const UINativeControl *)c size:(CGFloat)standard {
    UIFont *font = nil;
    id custom = c->fontFamily ? _fonts[nativeString(c->fontFamily)] : nil;
    if (custom) font = CFBridgingRelease(CTFontCreateWithGraphicsFont((__bridge CGFontRef)custom,
                                                                      c->fontSize ? c->fontSize : standard, NULL, NULL));
    return controlFont(c, standard, font);
}

- (UIButton *)buttonWithAction:(SEL)action {
    UIButton *button = [UIButton buttonWithType:UIButtonTypeSystem];
    [button addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    return button;
}

- (UIView *)make:(int)index {
    const UINativeControl *c = &_view.controls[index];
    switch (c->kind) {
        case UI_NATIVE_TEXT: {
            MocidaLabel *label = [[MocidaLabel alloc] init];
            label.numberOfLines = (c->value & UI_NATIVE_TEXT_WORD_WRAP) ? 0 : 1;
            return label;
        }
        case UI_NATIVE_BUTTON: {
            UIButton *button = [self buttonWithAction:@selector(pressed:)];
            UIButtonConfiguration *look = [UIButtonConfiguration filledButtonConfiguration];
#if defined(__IPHONE_26_0) && __IPHONE_OS_VERSION_MAX_ALLOWED >= __IPHONE_26_0
            if (@available(iOS 26.0, *)) {
                if (_view.material == UI_NATIVE_MATERIAL_GLASS) look = [UIButtonConfiguration glassButtonConfiguration];
            }
#endif
            look.baseForegroundColor = rgbColor(_palette.ink);
            if (_view.material != UI_NATIVE_MATERIAL_GLASS) look.baseBackgroundColor = rgbColor(_palette.surface);
            look.background.cornerRadius = UI_APPEARANCE_CONTROL_RADIUS;
            look.contentInsets = NSDirectionalEdgeInsetsMake(4, 8, 4, 8);
            look.titleLineBreakMode = NSLineBreakByTruncatingTail;
            button.configuration = look;
            return button;
        }
        case UI_NATIVE_LINK: {
            UIButton *link = [self buttonWithAction:@selector(followed:)];
            link.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
            link.accessibilityTraits = UIAccessibilityTraitLink;
            return link;
        }
        case UI_NATIVE_CHECKBOX:
        case UI_NATIVE_RADIO: {
            UIButton *button = [self buttonWithAction:c->kind == UI_NATIVE_RADIO ? @selector(chosen:)
                                                                                : @selector(checked:)];
            button.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
            return button;
        }
        case UI_NATIVE_TOGGLE: {
            MocidaSwitch *row = [[MocidaSwitch alloc] init];
            row.control.tag = index;
            [row.control addTarget:self action:@selector(switched:) forControlEvents:UIControlEventValueChanged];
            return row;
        }
        case UI_NATIVE_SLIDER: {
            UISlider *slider = [[UISlider alloc] init];
            slider.minimumValue = c->minimum;
            slider.maximumValue = c->maximum;
            [slider addTarget:self action:@selector(slid:) forControlEvents:UIControlEventValueChanged];
            return slider;
        }
        case UI_NATIVE_INPUT: {
            MocidaField *field = [[MocidaField alloc] init];
            field.delegate = self;
            field.secureTextEntry = c->value == 1;
            field.returnKeyType = c->maximum ? UIReturnKeySend : UIReturnKeyDone;
            field.backgroundColor = rgbColor(_palette.surface);
            field.layer.cornerRadius = UI_APPEARANCE_CONTROL_RADIUS;
            field.layer.cornerCurve = kCACornerCurveContinuous;
            field.clearButtonMode = UITextFieldViewModeWhileEditing;
            if (field.secureTextEntry) {
                field.autocorrectionType = UITextAutocorrectionTypeNo;
                field.autocapitalizationType = UITextAutocapitalizationTypeNone;
            }
            [field addTarget:self action:@selector(typed:) forControlEvents:UIControlEventEditingChanged];
            return field;
        }
        case UI_NATIVE_TEXTAREA: {
            MocidaTextView *text = [[MocidaTextView alloc] init];
            text.hint = [[UILabel alloc] init];
            text.hint.isAccessibilityElement = NO;
            [text addSubview:text.hint];
            text.textContainerInset = UIEdgeInsetsMake(10, 6, 10, 6);
            text.delegate = self;
            text.textColor = rgbColor(_palette.ink);
            text.layer.cornerRadius = UI_APPEARANCE_CONTROL_RADIUS;
            return text;
        }
        case UI_NATIVE_IMAGE: {
            MocidaImage *image = [[MocidaImage alloc] init];
            image.opaque = NO;
            image.clipsToBounds = YES;
            image.contentMode = UIViewContentModeRedraw;
            if (c->value == 1)
                [image addGestureRecognizer:[[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(touched:)]];
            return image;
        }
        case UI_NATIVE_PROGRESS:
            if (c->width == c->height) return [[MocidaRing alloc] init];
            return [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
        case UI_NATIVE_SPINNER: {
            UIActivityIndicatorView *spinner = [[UIActivityIndicatorView alloc]
                initWithActivityIndicatorStyle:c->width > 28 ? UIActivityIndicatorViewStyleLarge
                                                              : UIActivityIndicatorViewStyleMedium];
            spinner.color = rgbColor(_palette.accent);
            [spinner startAnimating];
            return spinner;
        }
        case UI_NATIVE_SCROLL: {
            MocidaScroll *scroll = [[MocidaScroll alloc] init];
            scroll.keyboardDismissMode = UIScrollViewKeyboardDismissModeInteractive;
            scroll.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
            return scroll;
        }
        case UI_NATIVE_TABS:
        case UI_NATIVE_TABS_DYNAMIC:
        case UI_NATIVE_SEGMENTED:
        case UI_NATIVE_SEGMENTED_SYSTEM_GLASS: {
            UISegmentedControl *bar = [[UISegmentedControl alloc] init];
            [bar addTarget:self action:@selector(selected:) forControlEvents:UIControlEventValueChanged];
            return bar;
        }
        case UI_NATIVE_RECTANGLE: {
            if (c->imageFit == UI_NATIVE_FILL_GLOW) return [[MocidaGlow alloc] init];
            MocidaFill *fill = [[MocidaFill alloc] init];
            fill.userInteractionEnabled = NO;
            return fill;
        }
        case UI_NATIVE_MATERIAL_REGION: {
            UIBlurEffectStyle style = (_view.flags & UI_NATIVE_DARK) ? UIBlurEffectStyleSystemThinMaterialDark
                                                                     : UIBlurEffectStyleSystemThinMaterialLight;
            UIVisualEffect *effect = [UIBlurEffect effectWithStyle:style];
#if defined(__IPHONE_26_0) && __IPHONE_OS_VERSION_MAX_ALLOWED >= __IPHONE_26_0
            if (@available(iOS 26.0, *)) {
                if (c->value == UI_NATIVE_MATERIAL_GLASS) effect = [[UIGlassEffect alloc] init];
            }
#endif
            UIVisualEffectView *region = [[UIVisualEffectView alloc] initWithEffect:effect];
            region.userInteractionEnabled = NO;
            region.layer.cornerCurve = kCACornerCurveContinuous;
            /* A blur is cut to its shape; glass has the shape itself, and light around it. */
            region.clipsToBounds = [effect isKindOfClass:[UIBlurEffect class]];
            return region;
        }
        case UI_NATIVE_MOUSE_AREA: {
            MocidaArea *area = [[MocidaArea alloc] init];
            area.touch = [rgbColor(_palette.ink) colorWithAlphaComponent:0.1];
            area.isAccessibilityElement = YES;
            area.accessibilityTraits = UIAccessibilityTraitButton;
            [area addTarget:self action:@selector(areaDown:event:) forControlEvents:UIControlEventTouchDown];
            [area addTarget:self action:@selector(areaMoved:event:)
                forControlEvents:UIControlEventTouchDragInside | UIControlEventTouchDragOutside];
            [area addTarget:self action:@selector(areaUp:event:)
                forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside | UIControlEventTouchCancel];
            return area;
        }
        default: { /* dialog and popup: a card for their children */
            UIView *card = [[UIView alloc] init];
            card.layer.cornerRadius = UI_APPEARANCE_PANEL_RADIUS;
            card.layer.cornerCurve = kCACornerCurveContinuous;
            card.clipsToBounds = YES;
            return card;
        }
    }
}

/* ---- the model to the views */

- (NSAttributedString *)title:(const UINativeControl *)c size:(CGFloat)size color:(UIColor *)color {
    return [[NSAttributedString alloc] initWithString:nativeString(c->text) attributes:@{
        NSFontAttributeName: [self fontFor:c size:size], NSForegroundColorAttributeName: color }];
}

- (void)sync {
    if (_over || !_started) return;
    const int32_t animation = nextAnimation;
    nextAnimation = 0;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    [UIView performWithoutAnimation:^{
        for (int i = 0; i < self->_view.count; ++i) {
            if (animation && !self->_fresh[i]) continue;
            [self syncControl:i];
            if (animation) self->_views[i].alpha = 0;
        }
    }];
    [CATransaction commit];
    if (animation)
        [UIView animateWithDuration:animation / 1000.0 delay:0
                            options:UIViewAnimationOptionCurveEaseInOut | UIViewAnimationOptionAllowUserInteraction |
                                    UIViewAnimationOptionBeginFromCurrentState
                         animations:^{
            for (int i = 0; i < self->_view.count; ++i) {
                if (self->_fresh[i]) self->_views[i].alpha = 1;
                else [self syncControl:i];
            }
        } completion:nil];
    _fresh.assign(_view.count, false);
}

/* How far the window goes on from the edges of the content area that a control touches. */
- (UIEdgeInsets)around:(const UINativeControl *)c {
    if (!self.superview) return UIEdgeInsetsZero;
    const CGRect window = [self convertRect:self.superview.bounds fromView:self.superview];
    const BOOL top = c->y == 0, bottom = c->y + c->height >= (int32_t)_size.height;
    return UIEdgeInsetsMake(top ? MAX(0, -CGRectGetMinY(window)) : 0, MAX(0, -CGRectGetMinX(window)),
        bottom ? MAX(0, CGRectGetMaxY(window) - _size.height) : 0, MAX(0, CGRectGetMaxX(window) - _size.width));
}

- (BOOL)overGlass:(int)index {
    const UINativeControl *c = &_view.controls[index];
    for (int i = 0; i < index; ++i) {
        const UINativeControl *under = &_view.controls[i];
        if (under->kind == UI_NATIVE_MATERIAL_REGION && _made[i].parent == _made[index].parent && c->x >= under->x &&
            c->y >= under->y && c->x + c->width <= under->x + under->width &&
            c->y + c->height <= under->y + under->height) return YES;
    }
    return NO;
}

- (void)syncControl:(int)index {
    const UINativeControl *c = &_view.controls[index];
    UIView *view = _views[index];
    UIColor *ink = rgbColor(_palette.ink);
    CGRect frame = CGRectMake(c->x, c->y, c->width, c->height);
    switch (c->kind) {
        case UI_NATIVE_TEXT: {
            MocidaLabel *label = (MocidaLabel *)view;
            NSString *text = nativeString(c->text);
            UIFont *font = [self fontFor:c size:UI_APPEARANCE_LABEL_SIZE];
            UIColor *color = c->textColor ? argbColor(c->textColor) : ink;
            if (c->value & UI_NATIVE_TEXT_MARKDOWN) {
                if ([label.source isEqualToString:text] && [label.sourceFont isEqual:font] &&
                    [label.sourceColor isEqual:color]) break;
                label.source = text;
                label.sourceFont = font;
                label.sourceColor = color;
                label.attributedText = markdownText(text, font, color);
                break;
            }
            // A streaming reply can sync the entire drawer. Avoid invalidating
            // unchanged labels; a previous markdown run must still be cleared.
            if (label.source || ![label.text isEqualToString:text]) label.text = text;
            label.source = nil;
            if (![label.font isEqual:font]) label.font = font;
            if (![label.textColor isEqual:color]) label.textColor = color;
            const NSTextAlignment alignment = (c->value & UI_NATIVE_TEXT_CENTER) ? NSTextAlignmentCenter
                : (c->value & UI_NATIVE_TEXT_RIGHT) ? NSTextAlignmentRight : NSTextAlignmentLeft;
            if (label.textAlignment != alignment) label.textAlignment = alignment;
            break;
        }
        case UI_NATIVE_BUTTON: {
            UIButton *button = (UIButton *)view;
            button.enabled = c->value == 0;
            NSAttributedString *title = [self title:c size:UI_APPEARANCE_BUTTON_SIZE
                                              color:button.enabled ? ink : rgbColor(_palette.disabledText)];
            UIButtonConfiguration *look = button.configuration;
            if (![look.attributedTitle isEqualToAttributedString:title]) {
                look.attributedTitle = title;
                button.configuration = look;
            }
            break;
        }
        case UI_NATIVE_LINK:
            [(UIButton *)view setAttributedTitle:[self title:c size:UI_APPEARANCE_LABEL_SIZE color:rgbColor(_palette.focus)]
                                        forState:UIControlStateNormal];
            break;
        case UI_NATIVE_CHECKBOX:
        case UI_NATIVE_RADIO: {
            UIButton *button = (UIButton *)view;
            NSAttributedString *title = [self title:c size:UI_APPEARANCE_LABEL_SIZE color:ink];
            if (button.selected == (c->value != 0) &&
                [button.configuration.attributedTitle isEqualToAttributedString:title]) break;
            const BOOL radio = c->kind == UI_NATIVE_RADIO;
            button.enabled = !radio || !(c->maximum & UI_NATIVE_RADIO_DISABLED);
            NSString *mark = radio ? (c->value ? @"largecircle.fill.circle" : @"circle")
                                   : (c->value ? @"checkmark.square.fill" : @"square");
            UIButtonConfiguration *look = [UIButtonConfiguration plainButtonConfiguration];
            look.image = [UIImage systemImageNamed:mark];
            look.imagePadding = 8;
            look.contentInsets = NSDirectionalEdgeInsetsZero;
            look.baseForegroundColor = rgbColor(c->value ? _palette.accent : _palette.muted);
            look.attributedTitle = title;
            button.configuration = look;
            button.selected = c->value != 0;
            break;
        }
        case UI_NATIVE_TOGGLE: {
            MocidaSwitch *row = (MocidaSwitch *)view;
            row.label.text = nativeString(c->text);
            row.label.font = [self fontFor:c size:UI_APPEARANCE_LABEL_SIZE];
            row.label.textColor = ink;
            row.control.accessibilityLabel = row.label.text;
            row.control.onTintColor = rgbColor(_palette.accent);
            if (row.control.on != (c->value != 0)) [row.control setOn:c->value != 0 animated:NO];
            break;
        }
        case UI_NATIVE_SLIDER: {
            UISlider *slider = (UISlider *)view;
            slider.minimumTrackTintColor = rgbColor(_palette.accent);
            slider.accessibilityLabel = nativeString(c->text);
            if (!slider.tracking && lroundf(slider.value) != c->value) slider.value = c->value;
            break;
        }
        case UI_NATIVE_INPUT: {
            UITextField *field = (UITextField *)view;
            NSString *text = nativeString(c->text);
            /* Text that an input method is still composing is not touched. */
            if (!field.markedTextRange && ![field.text isEqualToString:text]) field.text = text;
            field.font = [self fontFor:c size:16];
            field.textColor = c->textColor ? argbColor(c->textColor) : ink;
            NSString *hint = nativeString(c->assetPath);
            if (![field.attributedPlaceholder.string isEqualToString:hint])
                field.attributedPlaceholder = [[NSAttributedString alloc] initWithString:hint attributes:@{
                    NSForegroundColorAttributeName: rgbColor(_palette.muted) }];
            break;
        }
        case UI_NATIVE_TEXTAREA: {
            MocidaTextView *text = (MocidaTextView *)view;
            NSString *value = nativeString(c->text);
            if (!text.markedTextRange && ![text.text isEqualToString:value]) text.text = value;
            UIFont *font = [self fontFor:c size:16];
            if (![text.font isEqual:font]) text.font = font;
            text.backgroundColor = [self overGlass:index] ? UIColor.clearColor : rgbColor(_palette.surface);
            text.hint.text = nativeString(c->assetPath);
            text.hint.font = font;
            text.hint.textColor = rgbColor(_palette.muted);
            text.hint.hidden = text.text.length > 0;
            text.accessibilityLabel = text.hint.text;
            break;
        }
        case UI_NATIVE_IMAGE: {
            MocidaImage *image = (MocidaImage *)view;
            NSString *path = nativeString(c->assetPath);
            if (![image.path isEqualToString:path]) {
                image.path = path;
                NSString *symbol = symbolName(c->assetPath);
                image.image = symbol ? [UIImage systemImageNamed:symbol] : checkedImage(c->assetPath).image;
                image.symbol = symbol != nil;
                [image setNeedsDisplay];
            }
            UIColor *tint = c->textColor ? argbColor(c->textColor) : image.symbol ? ink : nil;
            if (image.tint != tint && ![image.tint isEqual:tint]) {
                image.tint = tint;
                [image setNeedsDisplay];
            }
            if (image.fit != c->imageFit) {
                image.fit = c->imageFit;
                [image setNeedsDisplay];
            }
            image.isAccessibilityElement = c->value == 1 || (c->text && *c->text);
            image.accessibilityTraits = c->value == 1 ? UIAccessibilityTraitImage | UIAccessibilityTraitButton
                                                      : UIAccessibilityTraitImage;
            image.accessibilityLabel = nativeString(c->text);
            break;
        }
        case UI_NATIVE_PROGRESS: {
            const float part = (float)((double)(c->value - (int64_t)c->minimum) / (double)((int64_t)c->maximum - c->minimum));
            UIColor *color = c->textColor ? argbColor(c->textColor) : rgbColor(_palette.accent);
            view.accessibilityLabel = nativeString(c->text);
            if ([view isKindOfClass:[MocidaRing class]]) {
                [(MocidaRing *)view show:part color:color];
                break;
            }
            ((UIProgressView *)view).progressTintColor = color;
            ((UIProgressView *)view).progress = part;
            break;
        }
        case UI_NATIVE_SCROLL: {
            MocidaScroll *scroll = (MocidaScroll *)view;
            const int axes = mocida_native_scroll_axes(c);
            const CGFloat width = (axes & UI_NATIVE_SCROLL_HORIZONTAL) ? c->minimum : c->width;
            const CGSize document = CGSizeMake(width, _info ? _info[index].contentHeight : c->height);
            UIEdgeInsets outside = UIEdgeInsetsZero;
            if (view.superview == self) {
                outside = [self around:c];
                frame = UIEdgeInsetsInsetRect(frame, UIEdgeInsetsMake(-outside.top, 0, -outside.bottom, 0));
            }
            [scroll place:frame outside:outside document:document follow:c->maximum];
            const BOOL vertical = (axes & UI_NATIVE_SCROLL_VERTICAL) != 0;
            if (scroll.alwaysBounceVertical != vertical) scroll.alwaysBounceVertical = vertical;
            break;
        }
        case UI_NATIVE_TABS:
        case UI_NATIVE_TABS_DYNAMIC:
        case UI_NATIVE_SEGMENTED:
        case UI_NATIVE_SEGMENTED_SYSTEM_GLASS: {
            UISegmentedControl *bar = (UISegmentedControl *)view;
            const UINativeContainerInfo *info = &_info[index];
            while ((int)bar.numberOfSegments > info->itemCount)
                [bar removeSegmentAtIndex:bar.numberOfSegments - 1 animated:NO];
            for (int j = 0; j < info->itemCount; ++j) {
                NSString *label = nativeString(info->items[j]);
                if (j >= (int)bar.numberOfSegments) [bar insertSegmentWithTitle:label atIndex:j animated:NO];
                else if (![[bar titleForSegmentAtIndex:j] isEqualToString:label]) [bar setTitle:label forSegmentAtIndex:j];
            }
            if (bar.selectedSegmentIndex != c->value) bar.selectedSegmentIndex = c->value;
            break;
        }
        case UI_NATIVE_RECTANGLE:
            if ([view isKindOfClass:[MocidaGlow class]]) {
                ((MocidaGlow *)view).depth = c->textColor;
                ((MocidaGlow *)view).radius = c->minimum;
                [view setNeedsLayout];
                break;
            }
            [(MocidaFill *)view applyControl:c];
            if (view.superview == self && c->width >= (int32_t)_size.width) {
                const UIEdgeInsets outside = [self around:c];
                frame = UIEdgeInsetsInsetRect(frame, UIEdgeInsetsMake(-outside.top, -outside.left, -outside.bottom, -outside.right));
            }
            break;
        case UI_NATIVE_MATERIAL_REGION: {
            const CGFloat radius = MIN(c->minimum / 16.0, MIN(c->width, c->height) / 2.0);
            view.layer.cornerRadius = radius;
#if defined(__IPHONE_26_0) && __IPHONE_OS_VERSION_MAX_ALLOWED >= __IPHONE_26_0
            if (@available(iOS 26.0, *)) {
                UIVisualEffectView *region = (UIVisualEffectView *)view;
                if (![region.effect isKindOfClass:[UIGlassEffect class]]) break;
                region.cornerConfiguration = [UICornerConfiguration configurationWithUniformRadius:[UICornerRadius fixedRadius:radius]];
                UIColor *tint = c->textColor ? [rgbColor(c->textColor) colorWithAlphaComponent:c->fontSize / 255.0] : nil;
                UIGlassEffect *glass = (UIGlassEffect *)region.effect;
                if (glass.tintColor == tint || [glass.tintColor isEqual:tint]) break;
                glass = [[UIGlassEffect alloc] init];
                glass.tintColor = tint;
                region.effect = glass; /* a change of the one it has is not seen */
            }
#endif
            break;
        }
        case UI_NATIVE_MOUSE_AREA:
            view.accessibilityLabel = nativeString(c->text);
            ((MocidaArea *)view).radius = c->minimum;
            break;
        case UI_NATIVE_POPUP:
            view.backgroundColor = argbColor(c->textColor);
            view.hidden = !c->value;
            break;
        case UI_NATIVE_DIALOG:
            view.backgroundColor = rgbColor(_palette.surface);
            view.accessibilityLabel = nativeString(c->text);
            _shade.hidden = !c->value;
            if (self.superview) _shade.frame = [self convertRect:self.superview.bounds fromView:self.superview];
            frame.origin = [_shade convertPoint:CGPointMake((_size.width - c->width) / 2, (_size.height - c->height) / 2)
                                       fromView:self];
            break;
    }
    if (!CGRectEqualToRect(view.frame, frame)) view.frame = frame;
}

/* ---- the views to the model */

- (void)pressed:(UIButton *)sender { [self emit:sender.tag value:1 text:NULL]; }

- (void)touched:(UITapGestureRecognizer *)sender { [self emit:sender.view.tag value:1 text:NULL]; }

- (void)followed:(UIButton *)sender {
    const char *address = _view.controls[sender.tag].assetPath;
    NSURL *url = address ? [NSURL URLWithString:nativeString(address)] : nil;
    if (url) [UIApplication.sharedApplication openURL:url options:@{} completionHandler:nil];
    [self emit:sender.tag value:1 text:NULL];
}

- (void)checked:(UIButton *)sender {
    UINativeControl *c = &_view.controls[sender.tag];
    c->value = !c->value;
    [self emit:sender.tag value:c->value text:NULL];
}

- (void)chosen:(UIButton *)sender {
    if (mocida_native_select_radio(&_view, (int)sender.tag)) [self emit:sender.tag value:1 text:NULL];
}

- (void)switched:(UISwitch *)sender {
    _view.controls[sender.tag].value = sender.on;
    [self emit:sender.tag value:sender.on text:NULL];
}

- (void)slid:(UISlider *)sender {
    UINativeControl *c = &_view.controls[sender.tag];
    const int32_t value = (int32_t)lroundf(sender.value);
    if (value == c->value) return;
    c->value = value;
    [self emit:sender.tag value:value text:NULL];
}

- (void)selected:(UISegmentedControl *)sender {
    const int32_t value = (int32_t)sender.selectedSegmentIndex;
    _view.controls[sender.tag].value = value;
    [self emit:sender.tag value:value text:NULL];
}

/* The caller keeps the text; until it has, a sync would put the old one back. */
- (void)typed:(UITextField *)sender {
    if (_over || !_started || !_view.onEvent) return;
    if (_view.onEvent(_view.userData, (int32_t)sender.tag, 0, sender.text.UTF8String ?: ""))
        [self finish:UI_NATIVE_COMPLETE];
    else [self poll];
}

- (BOOL)textFieldShouldReturn:(UITextField *)field {
    [field resignFirstResponder];
    if (_view.controls[field.tag].maximum) [self emit:field.tag value:1 text:NULL];
    return NO;
}

- (void)textViewDidChange:(UITextView *)view {
    ((MocidaTextView *)view).hint.hidden = view.text.length > 0;
    if (_over || !_started || !_view.onEvent) return;
    if (_view.onEvent(_view.userData, (int32_t)view.tag, 0, view.text.UTF8String ?: ""))
        [self finish:UI_NATIVE_COMPLETE];
    else [self poll];
}

/* Fingers do not hover: enter and leave go with the press. */
- (void)area:(UIControl *)area event:(UIEvent *)event code:(int32_t)code {
    const UINativeControl *c = &_view.controls[area.tag];
    if (c->maximum ? !(c->maximum & (1 << code)) : code != UI_NATIVE_MOUSE_CLICK) return;
    char text[32];
    const CGPoint at = [[event touchesForView:area].anyObject locationInView:self];
    snprintf(text, sizeof text, "%ld,%ld", lround(at.x), lround(at.y));
    [self emit:area.tag value:code text:c->value == UI_NATIVE_MOUSE_COORDINATES ? text : NULL];
}

- (void)areaDown:(UIControl *)area event:(UIEvent *)event {
    [self area:area event:event code:UI_NATIVE_MOUSE_ENTER];
    [self area:area event:event code:UI_NATIVE_MOUSE_PRESS];
}

- (void)areaMoved:(UIControl *)area event:(UIEvent *)event {
    [self area:area event:event code:UI_NATIVE_MOUSE_MOVE];
}

- (void)areaUp:(UIControl *)area event:(UIEvent *)event {
    UITouch *touch = [event touchesForView:area].anyObject;
    const BOOL inside = !touch || (touch.phase != UITouchPhaseCancelled &&
                                   CGRectContainsPoint(area.bounds, [touch locationInView:area]));
    if (inside) [self area:area event:event code:UI_NATIVE_MOUSE_CLICK];
    [self area:area event:event code:UI_NATIVE_MOUSE_LEAVE];
}
@end

/* ---- the application */

@interface MocidaController : UIViewController
@property(nonatomic, strong) MocidaScreen *screen;
@property(nonatomic) BOOL dark;
- (void)show:(MocidaScreen *)screen dark:(BOOL)dark;
@end

@implementation MocidaController {
    UILayoutGuide *_content;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = rgbColor(UIAppearance_GetPalette(1).paper);
    /* The guide follows the keyboard, and rests on the safe area without one. */
    _content = [[UILayoutGuide alloc] init];
    [self.view addLayoutGuide:_content];
    UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [_content.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
        [_content.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
        [_content.topAnchor constraintEqualToAnchor:safe.topAnchor],
        [_content.bottomAnchor constraintEqualToAnchor:self.view.keyboardLayoutGuide.topAnchor],
    ]];
}
- (UIStatusBarStyle)preferredStatusBarStyle {
    return self.dark ? UIStatusBarStyleLightContent : UIStatusBarStyleDarkContent;
}
- (CGSize)contentSize {
    [self.view layoutIfNeeded];
    return _content.layoutFrame.size;
}
- (void)show:(MocidaScreen *)screen dark:(BOOL)dark {
    /* An animated change of view fades the new one in over the old one. */
    const int32_t fade = self.screen ? nextAnimation : 0;
    nextAnimation = 0;
    MocidaScreen *before = self.screen;
    const CGRect place = before.frame;
    [before detach];
    if (fade) {
        before.translatesAutoresizingMaskIntoConstraints = YES;
        before.frame = place;
        [self.view addSubview:before];
    }
    self.screen = screen;
    self.dark = dark;
    self.overrideUserInterfaceStyle = dark ? UIUserInterfaceStyleDark : UIUserInterfaceStyleLight;
    self.view.backgroundColor = rgbColor(UIAppearance_GetPalette(dark).paper);
    screen.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:screen];
    [NSLayoutConstraint activateConstraints:@[
        [screen.leadingAnchor constraintEqualToAnchor:_content.leadingAnchor],
        [screen.trailingAnchor constraintEqualToAnchor:_content.trailingAnchor],
        [screen.topAnchor constraintEqualToAnchor:_content.topAnchor],
        [screen.bottomAnchor constraintEqualToAnchor:_content.bottomAnchor],
    ]];
    [self setNeedsStatusBarAppearanceUpdate];
    [self.view layoutIfNeeded];
    [screen start];
    if (!fade) return;
    screen.alpha = 0;
    [UIView animateWithDuration:fade / 1000.0 delay:0 options:UIViewAnimationOptionAllowUserInteraction
                     animations:^{ screen.alpha = 1; }
                     completion:^(BOOL done) {
        (void)done;
        [before removeFromSuperview];
    }];
}
@end

static MocidaController *controller;
static void (*readyCall)(void *);
static void *readyContext;

@interface MocidaScene : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@end

@implementation MocidaScene
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
      options:(UISceneConnectionOptions *)options {
    (void)session;
    if (![scene isKindOfClass:[UIWindowScene class]]) return;
    if (!controller) controller = [[MocidaController alloc] init];
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
    self.window.rootViewController = controller;
    [self.window makeKeyAndVisible];
    [self open:options.URLContexts];
    if (readyCall) {
        void (*call)(void *) = readyCall;
        readyCall = NULL;
        dispatch_async(dispatch_get_main_queue(), ^{ call(readyContext); });
    }
}
- (void)scene:(UIScene *)scene openURLContexts:(NSSet<UIOpenURLContext *> *)contexts {
    (void)scene;
    [self open:contexts];
}
/* An app that has its own URL scheme listens to this. */
- (void)open:(NSSet<UIOpenURLContext *> *)contexts {
    for (UIOpenURLContext *context in contexts) {
        NSURL *url = context.URL;
        dispatch_async(dispatch_get_main_queue(), ^{
            [NSNotificationCenter.defaultCenter postNotificationName:@"MocidaOpenURL" object:url];
        });
    }
}
@end

@interface MocidaApplication : UIResponder <UIApplicationDelegate>
@end

@implementation MocidaApplication
- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)options {
    (void)application;
    (void)options;
    return YES;
}
- (UISceneConfiguration *)application:(UIApplication *)application
    configurationForConnectingSceneSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options {
    (void)application;
    (void)options;
    UISceneConfiguration *scene = [[UISceneConfiguration alloc] initWithName:nil sessionRole:session.role];
    scene.delegateClass = [MocidaScene class];
    return scene;
}
@end

extern "C" void mocida_uikit_main(void (*ready)(void *), void *context) {
    readyCall = ready;
    readyContext = context;
    @autoreleasepool {
        char name[] = "mocida";
        char *arguments[] = { name, NULL };
        exit(UIApplicationMain(1, arguments, nil, NSStringFromClass([MocidaApplication class])));
    }
}

extern "C" void mocida_uikit_later(void (*call)(void *), void *context) {
    dispatch_async(dispatch_get_main_queue(), ^{ call(context); });
}

extern "C" int mocida_uikit_present(const UINativeView *view, const UINativeContainerInfo *info,
                                    void (*done)(void *, int), void *context) {
    if (!NSThread.isMainThread || !controller) return UI_NATIVE_UNAVAILABLE;
    if (!(info ? UINative_CheckTreeAssets(view, info) : UINative_CheckAssets(view)))
        return supported(view) ? UI_NATIVE_INVALID : UI_NATIVE_UNAVAILABLE;
    MocidaScreen *screen = [[MocidaScreen alloc] initWithView:view info:info done:done context:context];
    [controller show:screen dark:(view->flags & UI_NATIVE_DARK) != 0];
    return UI_NATIVE_COMPLETE;
}

extern "C" int mocida_uikit_renew(const UINativeView *view, const UINativeContainerInfo *info,
                                  void (*done)(void *, int), void *context) {
    MocidaScreen *screen = controller.screen;
    if (!NSThread.isMainThread || !screen || !info) return mocida_uikit_present(view, info, done, context);
    if (!UINative_CheckTreeAssets(view, info)) return supported(view) ? UI_NATIVE_INVALID : UI_NATIVE_UNAVAILABLE;
    if ((view->flags & UI_NATIVE_DARK) != (controller.dark ? UI_NATIVE_DARK : 0))
        return mocida_uikit_present(view, info, done, context);
    [screen renew:view info:info];
    return UI_NATIVE_COMPLETE;
}

extern "C" void mocida_uikit_size(int32_t *width, int32_t *height) {
    const CGSize size = controller ? [controller contentSize] : CGSizeZero;
    *width = (int32_t)size.width;
    *height = (int32_t)size.height;
}

extern "C" void UINative_RequestPoll(void) {
    static std::atomic<bool> asked;
    if (asked.exchange(true)) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        asked = false;
        [controller.screen poll];
    });
}

extern "C" uint32_t UINative_ContentScalePercent(void) {
    const CGFloat scale = controller.traitCollection.displayScale;
    return (uint32_t)lround(MAX(1.0, scale) * 100.0);
}

/* A view started from main() owns the application: it ends the process when it closes. */
typedef struct {
    const UINativeView *view;
    const UINativeContainerInfo *info;
} FirstView;

static void firstClosed(void *context, int result) {
    (void)context;
    exit(result == UI_NATIVE_COMPLETE ? 0 : 1);
}

static void firstReady(void *context) {
    const FirstView *first = (const FirstView *)context;
    const int result = mocida_uikit_present(first->view, first->info, firstClosed, NULL);
    if (result != UI_NATIVE_COMPLETE) firstClosed(NULL, result);
}

extern "C" int mocida_native_platform_run(const UINativeView *view, const UINativeContainerInfo *info,
                                          const UINativeSurface *surface, const UINativeCanvasBinding *canvases) {
    if (!NSThread.isMainThread || controller || surface || canvases || !supported(view))
        return UI_NATIVE_UNAVAILABLE;
    FirstView first = { view, info };
    mocida_uikit_main(firstReady, &first);
    return UI_NATIVE_ERROR;
}
