/*
 * mocida-sys: bindgen entry point.
 *
 * bindgen parses this file (with -I <MOCIDA_INCLUDE_DIR>) and emits one
 * Rust declaration per C symbol reachable from it.
 *
 * The legacy widget declarations use opaque compatibility types provided
 * by build.rs. The desktop binaries only link the native archive.
 */

#ifndef MOCIDA_SYS_WRAPPER_H
#define MOCIDA_SYS_WRAPPER_H

#include <uikit/app.h>
#include <uikit/canvas.h>
#include <uikit/event.h>
#include <uikit/reactive.h>
#include <uikit/bind.h>
#include <uikit/arena.h>
#include <uikit/asset.h>
#include <uikit/icon.h>
#include <uikit/walker.h>
#include <uikit/menu_bar.h>
#include <uikit/input.h>
#include <uikit/net.h>
#include <uikit/upscale.h>
#include <uikit/web.h>
#include <uikit/sound.h>
#include <uikit/gpu.h>
#include <uikit/shader.h>
#include <uikit/scene3d.h>
#include <uikit/gpu_mesh.h>
#ifdef _WIN32
#include <uikit/webview_dcomp.h>
#endif

#endif /* MOCIDA_SYS_WRAPPER_H */
