# Native WebView (experimental)

`WebView("about:blank", height: 218)` embeds a stock browser in a desktop form, without SDL. The example at [`mui/examples/native_webview.mui`](../../mui/examples/native_webview.mui) opens a blank document and never requests an external page. A literal `https://…` URL is also supported, with ordinary in-view links, scrolling and input.

| Host | Browser | Required to build or run |
| --- | --- | --- |
| Win32 | Microsoft Edge WebView2 child controller | [Official WebView2 SDK](https://www.nuget.org/packages/Microsoft.Web.WebView2) extracted locally and the [Evergreen Runtime](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/distribution) installed |
| GTK3 | WebKitGTK view | `webkit2gtk-4.1` development files (or `webkit2gtk-4.0` on older distributions) |
| AppKit | `WKWebView` | Apple's WebKit framework |

## Build and try

This feature is **off by default** so basic UI apps do not need a browser SDK or a browser process. Build the standalone C host:

```sh
cmake -S mocida/src/native -B build/native-webview -DMOCIDA_NATIVE_UI=ON -DMOCIDA_NATIVE_WEBVIEW=ON -DMOCIDA_BUILD_TESTS=ON
cmake --build build/native-webview --config Release
ctest --test-dir build/native-webview -C Release --output-on-failure -R 'webview|web-policy'
```

On Windows, add `-DMOCIDA_WEBVIEW2_NUGET_DIR=C:/path/to/extracted/sdk` to configure. It must contain `build/native/include/WebView2.h` and the architecture's `WebView2LoaderStatic.lib`.

Then build [`mui-native`](NATIVE_UI.md#standalone-mui-runner) against that archive: set `MOCIDA_LIB_DIR` to the directory containing the newly built archive, and set `MOCIDA_NATIVE_WEBVIEW=1` in your Cargo build environment. Windows also needs `MOCIDA_WEBVIEW2_NUGET_DIR` in that environment to resolve the static loader. Run:

```sh
mui-native --native-probe mui/examples/native_webview.mui
mui-native mui/examples/native_webview.mui
```

If the runtime is missing, strict native mode rejects the form; the hybrid launcher can use its existing fallback. A successful button probe verifies the declarative entry point, not that a remote page loaded. The Windows and GTK host tests use a loopback HTTP page, wait for a document title and require a real browser. The AppKit fixture checks a real `WKWebView`, a nonpersistent data store, and a title change on an in-memory page.

## Contract and limits

- The native declarative component is a top-level leaf, not a panel inside Scroll or Dialog and not a composited layer. It accepts one literal initial `url`, `src` or positional argument; omitting it loads `about:blank`. Computed URLs, rounded/bordered clip styling and native navigation commands are not implemented. The C control is `UI_NATIVE_WEBVIEW`, with the URL in `text`, and `UINative_WebViewAvailable()` checks opt-in availability before mounting.
- URL policy permits only literal `http://`, `https://` and exact `about:blank`; file, external-app and credentialed URLs are rejected. This is an ordinary browser subject to the platform's web security model, not a network allowlist or a browser suitable for embedding agent sign-in. Use trusted HTTPS content. The application exposes no page-to-native script bridge, opens no external pop-ups and blocks embedded downloads. GTK and AppKit also deny page file chooser requests.
- GTK uses an [ephemeral WebKit context](https://webkitgtk.org/reference/webkit2gtk/2.42.3/ctor.WebContext.new_ephemeral.html). AppKit uses a [nonpersistent WebKit data store](https://developer.apple.com/documentation/webkit/wkwebsitedatastore). Windows uses a separate [WebView2 InPrivate controller](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/multi-profile-support) in `%LOCALAPPDATA%\Mocida\NativeWebView`; the runtime can leave profile infrastructure on disk.
- For C hosts, `onEvent` gets value `1` after a completed main-page load. Title text is borrowed for the callback and can be empty or not yet populated. Windows asynchronously emits `-1` when opening the browser controller fails; normal page errors are handled by the browser. The declarative component exposes no load action yet.
