// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Wayland backend for ShellSurface. A minimal libwayland-client + xdg-shell
// toplevel that presents composited frames through a wl_shm software buffer.
// No EGL/GPU — the liberation host composites in software, so the cheapest
// correct path is an shm buffer we memcpy each frame into. See shell_surface.h.

#ifdef UNSAFE_BUFFERS_BUILD
// This window-system interop glue does row-by-row pixel blits via pointer
// arithmetic; the bounds are externally guaranteed by the frame/buffer sizes.
#pragma allow_unsafe_buffers
#endif

#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstring>
#include <memory>

#include "base/check.h"
#include "base/logging.h"
#include "liberation/shell/shell_surface.h"

#include <wayland-client.h>
#include <xdg-shell-client-protocol.h>

namespace liberation {
namespace {

class WaylandSurface : public ShellSurface {
 public:
  WaylandSurface() = default;
  ~WaylandSurface() override {
    DestroyBuffer();
    if (xdg_toplevel_) {
      xdg_toplevel_destroy(xdg_toplevel_);
    }
    if (xdg_surface_) {
      xdg_surface_destroy(xdg_surface_);
    }
    if (wl_surface_) {
      wl_surface_destroy(wl_surface_);
    }
    if (xdg_wm_base_) {
      xdg_wm_base_destroy(xdg_wm_base_);
    }
    if (shm_) {
      wl_shm_destroy(shm_);
    }
    if (compositor_) {
      wl_compositor_destroy(compositor_);
    }
    if (registry_) {
      wl_registry_destroy(registry_);
    }
    if (display_) {
      wl_display_disconnect(display_);
    }
  }

  // Connects, binds the required globals, creates an xdg toplevel, and
  // allocates the first buffer. Returns false on any failure.
  bool Init(const char* title, int width, int height) {
    width_ = width;
    height_ = height;
    display_ = wl_display_connect(nullptr);
    if (!display_) {
      return false;  // No Wayland session.
    }
    registry_ = wl_display_get_registry(display_);
    static const wl_registry_listener kRegistryListener = {
        &WaylandSurface::HandleGlobal, &WaylandSurface::HandleGlobalRemove};
    wl_registry_add_listener(registry_, &kRegistryListener, this);
    // Round-trip so the registry globals (compositor/shm/xdg_wm_base) arrive.
    wl_display_roundtrip(display_);
    if (!compositor_ || !shm_ || !xdg_wm_base_) {
      LOG(ERROR) << "wayland: missing required globals (compositor/shm/xdg)";
      return false;
    }

    static const xdg_wm_base_listener kWmBaseListener = {
        &WaylandSurface::HandleWmBasePing};
    xdg_wm_base_add_listener(xdg_wm_base_, &kWmBaseListener, this);

    wl_surface_ = wl_compositor_create_surface(compositor_);
    xdg_surface_ = xdg_wm_base_get_xdg_surface(xdg_wm_base_, wl_surface_);
    static const xdg_surface_listener kXdgSurfaceListener = {
        &WaylandSurface::HandleXdgSurfaceConfigure};
    xdg_surface_add_listener(xdg_surface_, &kXdgSurfaceListener, this);

    xdg_toplevel_ = xdg_surface_get_toplevel(xdg_surface_);
    static const xdg_toplevel_listener kToplevelListener = {
        &WaylandSurface::HandleToplevelConfigure,
        &WaylandSurface::HandleToplevelClose,
        &WaylandSurface::HandleToplevelConfigureBounds,
        &WaylandSurface::HandleToplevelWmCapabilities};
    xdg_toplevel_add_listener(xdg_toplevel_, &kToplevelListener, this);
    xdg_toplevel_set_title(xdg_toplevel_, title ? title : "blink-shell");
    xdg_toplevel_set_app_id(xdg_toplevel_, "org.liberation.blink-shell");

    wl_surface_commit(wl_surface_);
    // Wait for the initial configure (acked in the handler) before presenting.
    wl_display_roundtrip(display_);

    if (!CreateBuffer(width_, height_)) {
      return false;
    }
    return true;
  }

  // ShellSurface:
  int fd() const override { return wl_display_get_fd(display_); }

  void Dispatch() override {
    // Non-blocking read+dispatch. wl_display_dispatch() would BLOCK until an
    // event arrives, which wedges a static window (no input, no frame
    // callbacks), so do the canonical prepare_read / poll(0) / read_events
    // dance and only ever dispatch already-available events.
    wl_display_flush(display_);
    while (wl_display_prepare_read(display_) != 0) {
      wl_display_dispatch_pending(display_);
    }
    pollfd pfd = {wl_display_get_fd(display_), POLLIN, 0};
    if (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
      if (wl_display_read_events(display_) < 0) {
        closed_ = true;
        return;
      }
    } else {
      wl_display_cancel_read(display_);
    }
    if (wl_display_dispatch_pending(display_) < 0) {
      closed_ = true;
    }
  }

  void Present(const BlinkFrame& frame) override {
    if (frame.width <= 0 || frame.height <= 0 || !frame.pixels) {
      return;
    }
    if (frame.width != width_ || frame.height != height_ || !data_) {
      if (!CreateBuffer(frame.width, frame.height)) {
        return;
      }
    }
    // Copy row by row to honor differing strides (frame.stride may exceed
    // width*4 from the compositor's row alignment).
    const int row_bytes = width_ * 4;
    const auto* src = static_cast<const uint8_t*>(frame.pixels);
    auto* dst = static_cast<uint8_t*>(data_);
    for (int y = 0; y < height_; ++y) {
      memcpy(dst + static_cast<size_t>(y) * row_bytes,
             src + static_cast<size_t>(y) * frame.stride, row_bytes);
    }
    wl_surface_attach(wl_surface_, buffer_, 0, 0);
    wl_surface_damage_buffer(wl_surface_, 0, 0, width_, height_);
    wl_surface_commit(wl_surface_);
    wl_display_flush(display_);
  }

  int width() const override { return width_; }
  int height() const override { return height_; }
  float device_scale() const override { return 1.0f; }
  bool closed() const override { return closed_; }

 private:
  bool CreateBuffer(int width, int height) {
    DestroyBuffer();
    width_ = width;
    height_ = height;
    const int stride = width * 4;
    const size_t size = static_cast<size_t>(stride) * height;
    int fd = memfd_create("liberation-wl-shm", MFD_CLOEXEC);
    if (fd < 0) {
      LOG(ERROR) << "wayland: memfd_create failed";
      return false;
    }
    if (ftruncate(fd, size) < 0) {
      close(fd);
      return false;
    }
    void* data =
        mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
      close(fd);
      return false;
    }
    wl_shm_pool* pool = wl_shm_create_pool(shm_, fd, size);
    buffer_ = wl_shm_pool_create_buffer(pool, 0, width, height, stride,
                                        WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);  // The pool/buffer keep the mapping alive via dup'd fd.
    data_ = data;
    data_size_ = size;
    return true;
  }

  void DestroyBuffer() {
    if (buffer_) {
      wl_buffer_destroy(buffer_);
      buffer_ = nullptr;
    }
    if (data_) {
      munmap(data_, data_size_);
      data_ = nullptr;
      data_size_ = 0;
    }
  }

  // --- Wayland listener trampolines (data == this) ---
  static void HandleGlobal(void* data,
                           wl_registry* registry,
                           uint32_t name,
                           const char* interface,
                           uint32_t version) {
    auto* self = static_cast<WaylandSurface*>(data);
    if (strcmp(interface, wl_compositor_interface.name) == 0) {
      self->compositor_ = static_cast<wl_compositor*>(wl_registry_bind(
          registry, name, &wl_compositor_interface, version < 4 ? version : 4));
    } else if (strcmp(interface, wl_shm_interface.name) == 0) {
      self->shm_ = static_cast<wl_shm*>(
          wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
      self->xdg_wm_base_ = static_cast<xdg_wm_base*>(
          wl_registry_bind(registry, name, &xdg_wm_base_interface, 1));
    }
  }
  static void HandleGlobalRemove(void*, wl_registry*, uint32_t) {}

  static void HandleWmBasePing(void*, xdg_wm_base* wm_base, uint32_t serial) {
    xdg_wm_base_pong(wm_base, serial);
  }

  static void HandleXdgSurfaceConfigure(void* data,
                                        xdg_surface* surface,
                                        uint32_t serial) {
    xdg_surface_ack_configure(surface, serial);
    auto* self = static_cast<WaylandSurface*>(data);
    self->configured_ = true;
  }

  static void HandleToplevelConfigure(void* data,
                                      xdg_toplevel*,
                                      int32_t width,
                                      int32_t height,
                                      wl_array*) {
    auto* self = static_cast<WaylandSurface*>(data);
    // 0x0 means "you decide"; keep the current/requested size.
    if (width > 0 && height > 0 &&
        (width != self->width_ || height != self->height_)) {
      self->CreateBuffer(width, height);
      if (self->resize_callback_) {
        self->resize_callback_(width, height);
      }
    }
  }
  static void HandleToplevelClose(void* data, xdg_toplevel*) {
    static_cast<WaylandSurface*>(data)->closed_ = true;
  }
  static void HandleToplevelConfigureBounds(void*,
                                            xdg_toplevel*,
                                            int32_t,
                                            int32_t) {}
  static void HandleToplevelWmCapabilities(void*, xdg_toplevel*, wl_array*) {}

  wl_display* display_ = nullptr;
  wl_registry* registry_ = nullptr;
  wl_compositor* compositor_ = nullptr;
  wl_shm* shm_ = nullptr;
  xdg_wm_base* xdg_wm_base_ = nullptr;
  wl_surface* wl_surface_ = nullptr;
  xdg_surface* xdg_surface_ = nullptr;
  xdg_toplevel* xdg_toplevel_ = nullptr;
  wl_buffer* buffer_ = nullptr;

  void* data_ = nullptr;
  size_t data_size_ = 0;
  int width_ = 0;
  int height_ = 0;
  bool configured_ = false;
  bool closed_ = false;
};

}  // namespace

std::unique_ptr<ShellSurface> CreateWaylandSurface(const char* title,
                                                   int width,
                                                   int height) {
  auto surface = std::make_unique<WaylandSurface>();
  if (!surface->Init(title, width, height)) {
    return nullptr;
  }
  return surface;
}

}  // namespace liberation
