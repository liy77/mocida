# Embedded native Video

`mui/examples/native_video.mui` shows a local H.264/AAC clip inside the native
form, next to ordinary native controls. There is no external player process
or second window. The source is a literal relative to the .mui document.
Absolute paths, URLs, paths or symlinks escaping the document, audio-only media, corrupt
files, and missing codecs fail closed in strict native mode. Auto mode can
use SDL before the form is shown; it does not replay events after launch.

```mui
Video("assets/native-video/bounce.mp4", width: 360, height: 202,
      fillMode: cover, radius: 16, autoplay: true, repeat: true, muted: true)
```

The native leaf supports one local movie per form and steady explicit
options: `width`, `height`, `fillMode: fit|cover|stretch` (`scale` alias),
`radius`, `autoplay`, `repeat` and `muted`, plus linear `volume: 0..1`.
Omit autoplay to keep the first decoded frame. The file limit is 256 MiB
and the frame limit is 4096×2160. Runtime source switching, seeking,
transport controls, playback callbacks, streams, unusual fill modes and
the imperative SDL video API are not in this declarative subset.

GTK uses GStreamer App and Video libraries, autodetecting the optional
development packages. `MOCIDA_NATIVE_GTK_VIDEO=OFF` disables this path.
Install compatible GStreamer demuxer/codec plugins for the formats you
intend to play. The pipeline uses a local file input, a bounded appsink
queue, a GTK/Cairo child and native audio output. The latest frame is
painted on the GTK thread; idle and paused windows do not run an app
ticker. This is not a GPU-only compositing claim. Muted fixtures work
without an active audio device.

```sh
cmake -S mocida/src/native -B build/native -DMOCIDA_BUILD_TESTS=ON
cmake --build build/native
ctest --test-dir build/native -V -R '^native-gtk-video$'
```

Run the GTK test using a local or private desktop. It draws and hashes
the movie's actual GTK pixels, checks that a paused clip stays fixed,
and observes changes after the end of the first autoplay cycle.

The test media was generated solely for Mocida; no third-party video
or audio is included. The source ball is GStreamer's built-in
`videotestsrc`; its quiet audio is a synthesised tone. The demo is muted.

## macOS AppKit

For self-contained MP4, M4V and MOV video, AppKit uses Apple's
[AVPlayerLayer](https://developer.apple.com/documentation/avfoundation/avplayerlayer)
inside the native form. It keeps native compositing and playback timing
rather than reading back every frame. The preflight decodes one frame,
rejects externally referenced or protected tracks, and has a two-second
wait limit. AppKit supplies playback and codec support; GStreamer is not
needed on macOS.

```sh
cmake -S mocida/src/native -B build/native -DMOCIDA_BUILD_TESTS=ON
cmake --build build/native
ctest --test-dir build/native -V -R '^native-appkit-video-decode$'
./build/native/native_appkit_video "$PWD/mui/examples/assets/native-video/bounce.mp4" --visible
```

Run the last command on a Mac with a WindowServer display. It checks a
real ready-for-display AVPlayerLayer, moving playback time and looping;
the decode test does not claim visible playback. The AppKit route is
experimental until a macOS build and window check have been verified.
