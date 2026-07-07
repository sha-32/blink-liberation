// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Project Liberation public C API ("liberation-1").
//
// This is the entire embedder surface for blink-shell and any other consumer
// of the liberated Blink engine. It is C-callable and ABI-forward-compatible:
// option/delegate structs lead with a `struct_size` field so a newer header can
// add trailing fields without breaking an older caller (the implementation only
// reads fields covered by the size the caller passed).
//
// Model (see specs/liberating-blink/5-api-shell.md):
//   - One BlinkContext per process (the engine is a process-global singleton in
//     v1). One rendering BlinkView per process (the compositor frame-sink hook
//     is process-global). One window-or-headless BlinkSurface per view.
//   - Presentation is off-screen-rendering (OSR): a BlinkSurface delivers each
//     composited frame as a software pixel buffer through a present callback.
//     The embedder (e.g. blink-shell) blits that buffer to a window. The API
//     itself links no window system.
//   - Single-threaded: every function must be called on the thread that created
//     the BlinkContext (the engine's main thread). Callbacks fire on that same
//     thread.

#ifndef LIBERATION_API_INCLUDE_BLINK_BLINK_H_
#define LIBERATION_API_INCLUDE_BLINK_BLINK_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- Opaque handles --------------------------------------------------------

// The engine instance. Owns the Blink runtime + process-global host services.
typedef struct BlinkContext BlinkContext;

// One page: a Blink WebView + main frame + compositing widget.
typedef struct BlinkView BlinkView;

// A presentation target: an OSR present callback, or a built-in headless
// backbuffer.
typedef struct BlinkSurface BlinkSurface;

// ---- Enums -----------------------------------------------------------------

// Pixel format of a delivered frame. v1 produces premultiplied BGRA8888, the
// host software compositor's native order.
typedef enum {
  BLINK_FORMAT_BGRA8888 = 0,
} BlinkPixelFormat;

// BlinkEvent.type discriminator (see blink_view_send_event).
typedef enum {
  BLINK_EVENT_MOUSE_MOVE = 0,
  BLINK_EVENT_MOUSE_DOWN = 1,
  BLINK_EVENT_MOUSE_UP = 2,
  BLINK_EVENT_WHEEL = 3,
  BLINK_EVENT_KEY_DOWN = 4,
  BLINK_EVENT_KEY_UP = 5,
} BlinkEventType;

// ---- Structs ---------------------------------------------------------------

// One composited frame handed to a surface's present callback. `pixels` points
// at `height * stride` bytes in `format`, valid only for the duration of the
// callback; copy what you need to keep.
typedef struct {
  size_t struct_size;
  const void* pixels;
  int32_t width;
  int32_t height;
  int32_t stride;  // bytes per row
  int32_t format;  // BlinkPixelFormat
} BlinkFrame;

// Options for blink_context_new. Pass NULL for all defaults.
typedef struct {
  size_t struct_size;
  int32_t enable_devtools;  // non-zero: start the CDP server
  int32_t devtools_port;    // listen port; 0 = ephemeral. Ignored unless above.
} BlinkContextOptions;

// Options for blink_view_new. Pass NULL for defaults (1024x768 @ 1.0).
typedef struct {
  size_t struct_size;
  int32_t width;
  int32_t height;
  float device_scale;
} BlinkViewOptions;

// Delivered to a surface's present callback once per composited frame.
typedef void (*BlinkPresentCallback)(void* user_data, const BlinkFrame* frame);

// Configures an OSR (off-screen-rendering) surface. The embedder supplies a
// present callback that receives software pixels; the embedder is responsible
// for putting them on screen.
typedef struct {
  size_t struct_size;
  int32_t width;
  int32_t height;
  float device_scale;
  void* user_data;
  BlinkPresentCallback present;
} BlinkSurfaceConfig;

// Navigation/load observer. All callbacks are optional (leave NULL to ignore).
typedef struct {
  size_t struct_size;
  void* user_data;
  void (*did_start_load)(void* user_data, const char* url);
  void (*did_finish_load)(void* user_data, const char* url);
  void (*did_fail_load)(void* user_data, const char* url, int32_t net_error);
  void (*did_change_title)(void* user_data, const char* title);
} BlinkNavigationDelegate;

// An injected input event (see blink_view_send_event). Coordinates are in CSS
// (device-independent) pixels relative to the view's top-left.
typedef struct {
  size_t struct_size;
  int32_t type;       // BlinkEventType
  int32_t x;          // mouse/wheel position
  int32_t y;
  int32_t button;     // 0=left 1=middle 2=right (mouse down/up)
  int32_t modifiers;  // reserved; pass 0
  int32_t key_code;   // platform key code (key events)
  double delta_x;     // wheel scroll delta
  double delta_y;
} BlinkEvent;

// Result callback for blink_view_evaluate_script. `json_result` is the script's
// completion value stringified (NULL if none/error); `ok` is non-zero on
// success. The string is valid only for the duration of the callback.
typedef void (*BlinkScriptCallback)(void* user_data,
                                    const char* json_result,
                                    int32_t ok);

// ---- Library / version -----------------------------------------------------

// Human-readable version string, e.g. "149.0.7827.10 (liberation-1)". The
// returned pointer is static; do not free.
const char* blink_version_string(void);

// Component version numbers. Any out-param may be NULL.
void blink_version(int32_t* major,
                   int32_t* minor,
                   int32_t* build,
                   int32_t* patch);

// ---- Context lifecycle -----------------------------------------------------

// Brings up the Blink engine in-process and returns the context. Idempotent at
// the engine level (the runtime initializes once per process); calling twice
// returns a second handle over the same runtime. Must be the first API call,
// on the thread that will host the engine. Returns NULL on failure.
BlinkContext* blink_context_new(const BlinkContextOptions* options);

// Tears down the context. Detach and delete all views/surfaces first. After
// this the process should exit; the engine runtime is not re-initializable.
void blink_context_delete(BlinkContext* context);

// Runs the engine's main loop until blink_context_quit is called. Window
// events, network completions, timers, and frame presents are all serviced
// here. Returns the exit code passed to blink_context_quit (0 by default).
int32_t blink_context_run(BlinkContext* context);

// Asks the main loop started by blink_context_run to stop with `exit_code`.
// Safe to call from any API callback. No-op if the loop is not running.
void blink_context_quit(BlinkContext* context, int32_t exit_code);

// ---- Surface lifecycle -----------------------------------------------------

// Creates an OSR surface that delivers composited frames to config->present.
// The embedder owns the surface; delete it after detaching it from its view.
// Returns NULL on invalid config.
BlinkSurface* blink_surface_create(const BlinkSurfaceConfig* config);

// Creates a built-in headless surface: frames are kept in an in-memory
// backbuffer (readable via blink_view_capture_png) and never displayed. Used
// for tests, screenshots, and servers.
BlinkSurface* blink_surface_create_headless(int32_t width, int32_t height);

// Destroys a surface. Must be detached from its view first.
void blink_surface_delete(BlinkSurface* surface);

// Updates a surface's pixel size and device scale (e.g. after a window
// resize). The next present uses the new dimensions.
void blink_surface_resize(BlinkSurface* surface,
                          int32_t width,
                          int32_t height,
                          float device_scale);

// ---- View lifecycle --------------------------------------------------------

// Creates a page in the given context. Returns NULL on failure. In v1 only one
// rendering view per process is supported (see file header).
BlinkView* blink_view_new(BlinkContext* context,
                          const BlinkViewOptions* options);

// Destroys a view. Detaches its surface first if still attached.
void blink_view_delete(BlinkView* view);

// Attaches a surface as the view's present target and routes composited frames
// to it. Replaces any previously attached surface. Pass the surface that will
// receive blink_view_present output.
void blink_view_attach_surface(BlinkView* view, BlinkSurface* surface);

// Detaches the current surface; subsequent composites present nowhere until a
// new surface is attached.
void blink_view_detach_surface(BlinkView* view);

// ---- Navigation / content --------------------------------------------------

// Loads a URL. http(s) is fetched through the host network stack; about:blank,
// about:, and data: URLs commit directly. Load progress is reported through the
// navigation delegate, if set.
void blink_view_load_url(BlinkView* view, const char* url);

// Commits an in-memory HTML document with `base_url` as its document URL
// (subresources resolve relative to it). No main-resource fetch occurs.
void blink_view_load_html(BlinkView* view,
                          const char* base_url,
                          const char* html);

// Reloads the current URL. No-op if nothing has been loaded.
void blink_view_reload(BlinkView* view);

// Stops the in-flight main-resource load, if any.
void blink_view_stop(BlinkView* view);

// Resizes the view's layout/compositing viewport. Pair with a matching
// blink_surface_resize on its surface, then blink_view_present.
void blink_view_resize(BlinkView* view,
                       int32_t width,
                       int32_t height,
                       float device_scale);

// ---- Present ---------------------------------------------------------------

// Composites the current document and submits one frame to the attached
// surface. v1 has no continuous animation loop: call this after a load
// completes, after a resize, or on a window expose. The present callback fires
// on a subsequent turn of the main loop.
void blink_view_present(BlinkView* view);

// ---- Scripting -------------------------------------------------------------

// Evaluates JavaScript in the view's main world. If `callback` is non-NULL it
// receives the stringified completion value. Side effects (DOM mutation, etc.)
// apply synchronously before the call returns.
void blink_view_evaluate_script(BlinkView* view,
                                const char* javascript,
                                BlinkScriptCallback callback,
                                void* user_data);

// ---- Input -----------------------------------------------------------------

// Injects an input event into the view (see BlinkEvent). v1 supports mouse
// move/down/up, wheel, and key down/up.
void blink_view_send_event(BlinkView* view, const BlinkEvent* event);

// ---- Delegates / capture ---------------------------------------------------

// Sets (or clears, with NULL) the navigation delegate. The struct is copied;
// the embedder need not keep it alive.
void blink_view_set_navigation_delegate(BlinkView* view,
                                        const BlinkNavigationDelegate* delegate);

// Encodes the most recently presented frame as a PNG written to `path`. Returns
// non-zero on success. Requires a frame to have been presented.
int32_t blink_view_capture_png(BlinkView* view, const char* path);

// The current document title. Pointer valid until the next API call on this
// view; copy if needed.
const char* blink_view_title(BlinkView* view);

// The current document URL. Pointer valid until the next API call on this view.
const char* blink_view_url(BlinkView* view);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // LIBERATION_API_INCLUDE_BLINK_BLINK_H_
