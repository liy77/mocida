#ifndef MOCIDA_JS_CANVAS_COMMANDS_H
#define MOCIDA_JS_CANVAS_COMMANDS_H

#include <node_api.h>
#include <uikit/canvas_painter.h>

/* The painter is borrowed only for this native frame. Commands never contain OS handles. */
int mocida_js_canvas_submit(napi_env env, const UICanvasPainter *p, napi_value commands);

#endif
