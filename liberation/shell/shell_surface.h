// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// ShellSurface — a real on-screen window that the blink-shell reference
// embedder presents composited frames into. This is the windowing half of
// Phase 5's OSR (off-screen-rendering) surface model: the engine produces
// software frames through the public C API's present callback
// (BlinkSurfaceConfig.present), and a ShellSurface blits each frame to a native
// window. The engine (liberation/api) links no window system; only the shell
// does — Wayland (primary) and X11 (fallback) live here.
//
// Threading: single-threaded. Every method runs on the shell's main thread
// (the engine's main thread). The window's display fd (fd()) is watched by the
// shell's event pump (Phase 5c); when it signals readable, the pump calls
// Dispatch() to drain pending window events.

#ifndef LIBERATION_SHELL_SHELL_SURFACE_H_
#define LIBERATION_SHELL_SHELL_SURFACE_H_

#include <functional>
#include <memory>

#include "blink/blink.h"

namespace liberation {

class ShellSurface {
 public:
  // Called from within Dispatch() when the window is resized; carries the new
  // pixel size. The embedder typically resizes the BlinkView/BlinkSurface and
  // re-presents.
  using ResizeCallback = std::function<void(int width, int height)>;
  // Called from within Dispatch() when the window needs repainting (expose).
  using RedrawCallback = std::function<void()>;

  virtual ~ShellSurface();

  ShellSurface(const ShellSurface&) = delete;
  ShellSurface& operator=(const ShellSurface&) = delete;

  // The pollable display-connection fd. The event pump watches it for
  // readability and calls Dispatch() when it fires.
  virtual int fd() const = 0;

  // Drains pending window-system events (resize / expose / close). Must be
  // called when fd() is readable; safe to call speculatively too.
  virtual void Dispatch() = 0;

  // Blits one composited software frame (BLINK_FORMAT_BGRA8888) to the window.
  // This is the target of the public API's present callback; see PresentThunk.
  virtual void Present(const BlinkFrame& frame) = 0;

  virtual int width() const = 0;
  virtual int height() const = 0;
  virtual float device_scale() const = 0;

  // True once the user has asked to close the window (compositor close / WM
  // delete). The event pump should quit.
  virtual bool closed() const = 0;

  void set_resize_callback(ResizeCallback callback) {
    resize_callback_ = std::move(callback);
  }
  void set_redraw_callback(RedrawCallback callback) {
    redraw_callback_ = std::move(callback);
  }

  // Adapter so a ShellSurface* can be used directly as the
  // BlinkSurfaceConfig.present / user_data pair.
  static void PresentThunk(void* user_data, const BlinkFrame* frame) {
    if (user_data && frame) {
      static_cast<ShellSurface*>(user_data)->Present(*frame);
    }
  }

 protected:
  ShellSurface();

  ResizeCallback resize_callback_;
  RedrawCallback redraw_callback_;
};

// Opens a native window titled `title` at the requested pixel size and returns
// a ShellSurface for it. Tries Wayland first, then X11. Returns nullptr if no
// display is available (no $WAYLAND_DISPLAY connection and no $DISPLAY) or
// window creation fails.
std::unique_ptr<ShellSurface> CreateShellSurface(const char* title,
                                                 int width,
                                                 int height);

// Backend constructors (exposed for the factory and tests). Each returns
// nullptr if its display system is unavailable.
std::unique_ptr<ShellSurface> CreateWaylandSurface(const char* title,
                                                   int width,
                                                   int height);
std::unique_ptr<ShellSurface> CreateX11Surface(const char* title,
                                               int width,
                                               int height);

}  // namespace liberation

#endif  // LIBERATION_SHELL_SHELL_SURFACE_H_
