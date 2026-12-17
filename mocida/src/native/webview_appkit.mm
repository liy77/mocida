/* Native WKWebView child with no script bridge or persistent website data. */
#import <WebKit/WebKit.h>
#include "web_input.h"
#include "webview_appkit.h"

@interface MocidaWKView : WKWebView <WKNavigationDelegate, WKUIDelegate>
@property(nonatomic, copy) void (^finished)(const char *);
@end

@implementation MocidaWKView

- (void)webView:(WKWebView *)web decidePolicyForNavigationAction:(WKNavigationAction *)action
    decisionHandler:(void (^)(WKNavigationActionPolicy))decide {
    (void)web;
    const char *url = action.request.URL.absoluteString.UTF8String;
    decide(action.targetFrame && mocida_native_web_url(url)
        ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}

- (void)webView:(WKWebView *)web decidePolicyForNavigationResponse:(WKNavigationResponse *)response
    decisionHandler:(void (^)(WKNavigationResponsePolicy))decide {
    (void)web;
    NSURLResponse *i = response.response;
    NSString *disposition = nil;
    if ([i isKindOfClass:NSHTTPURLResponse.class]) {
        for (id key in ((NSHTTPURLResponse *)i).allHeaderFields)
            if ([key isKindOfClass:NSString.class] &&
                [(NSString *)key caseInsensitiveCompare:@"Content-Disposition"] == NSOrderedSame)
                disposition = ((NSHTTPURLResponse *)i).allHeaderFields[key];
    }
    decide(response.canShowMIMEType && ![disposition.lowercaseString hasPrefix:@"attachment"]
        ? WKNavigationResponsePolicyAllow : WKNavigationResponsePolicyCancel);
}

- (WKWebView *)webView:(WKWebView *)web createWebViewWithConfiguration:(WKWebViewConfiguration *)config
    forNavigationAction:(WKNavigationAction *)action windowFeatures:(WKWindowFeatures *)features {
    (void)web;
    (void)config;
    (void)action;
    (void)features;
    return nil; /* this control never opens external windows */
}

- (void)webView:(WKWebView *)web runOpenPanelWithParameters:(WKOpenPanelParameters *)params
    initiatedByFrame:(WKFrameInfo *)frame completionHandler:(void (^)(NSArray<NSURL *> *))done {
    (void)web;
    (void)params;
    (void)frame;
    done(nil);
}

#if defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 120000
- (void)webView:(WKWebView *)web requestMediaCapturePermissionForOrigin:(WKSecurityOrigin *)origin
    initiatedByFrame:(WKFrameInfo *)frame type:(WKMediaCaptureType)type
    decisionHandler:(void (^)(WKPermissionDecision))decide API_AVAILABLE(macos(12.0)) {
    (void)web;
    (void)origin;
    (void)frame;
    (void)type;
    decide(WKPermissionDecisionDeny);
}
#endif

- (void)webView:(WKWebView *)web didFinishNavigation:(WKNavigation *)navigation {
    (void)navigation;
    if (self.finished) self.finished(web.title.UTF8String);
}
@end

NSView *mocida_appkit_webview_create(const char *url, void (^finished)(const char *)) {
    NSString *text = [NSString stringWithUTF8String:url];
    NSURL *uri = text ? [NSURL URLWithString:text] : nil;
    if (!uri) return nil;
    WKWebViewConfiguration *config = [WKWebViewConfiguration new];
    config.websiteDataStore = WKWebsiteDataStore.nonPersistentDataStore;
    config.preferences.javaScriptCanOpenWindowsAutomatically = NO;
    MocidaWKView *web = [[MocidaWKView alloc] initWithFrame:NSZeroRect configuration:config];
    web.finished = finished;
    web.navigationDelegate = web;
    web.UIDelegate = web;
    [web loadRequest:[NSURLRequest requestWithURL:uri]];
    return web;
}
