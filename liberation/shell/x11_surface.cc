// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// X11 fallback backend for ShellSurface. Xlib + MIT-SHM (XShmPutImage), with a
// plain-XPutImage fallback when SHM is unavailable (e.g. a remote display).
// Presents the host's software BGRA frames into a window. See shell_surface.h.
//
// Xlib leaks macros (None/Bool/Status/...) that clash with Chromium/libc++
// headers, so this TU includes all C++/base headers FIRST and the Xlib headers
// LAST, and uses no Chromium headers afterward.

#ifdef UNSAFE_BUFFERS_BUILD
// This window-system interop glue does row-by-row pixel blits via pointer
// arithmetic; the bounds are externally guaranteed by the frame/image sizes.
#pragma allow_unsafe_buffers
#endif

#include <cstring>
#include <memory>

#include "base/check.h"
#include "base/logging.h"
#include "liberation/shell/shell_surface.h"

#include <sys/ipc.h>
#include <sys/shm.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>

namespace liberation {
namespace {

class X11Surface : public ShellSurface {
 public:
  X11Surface() = default;
  ~X11Surface() override {
    DestroyImage();
    if (gc_) {
      XFreeGC(display_, gc_);
    }
    if (window_) {
      XDestroyWindow(display_, window_);
    }
    if (display_) {
      XCloseDisplay(display_);
    }
  }

  bool Init(const char* title, int width, int height) {
    width_ = width;
    height_ = height;
    display_ = XOpenDisplay(nullptr);
    if (!display_) {
      return false;  // No X display.
    }
    screen_ = DefaultScreen(display_);
    visual_ = DefaultVisual(display_, screen_);
    depth_ = DefaultDepth(display_, screen_);
    if (depth_ < 24) {
      LOG(ERROR) << "x11: need a 24/32-bit TrueColor visual, got depth "
                 << depth_;
      return false;
    }

    window_ = XCreateSimpleWindow(
        display_, RootWindow(display_, screen_), 0, 0, width, height, 0,
        BlackPixel(display_, screen_), BlackPixel(display_, screen_));
    if (title) {
      XStoreName(display_, window_, title);
    }
    XSelectInput(display_, window_,
                 ExposureMask | StructureNotifyMask | KeyPressMask |
                     KeyReleaseMask | ButtonPressMask | ButtonReleaseMask |
                     PointerMotionMask);
    wm_delete_ = XInternAtom(display_, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(display_, window_, &wm_delete_, 1);
    XMapWindow(display_, window_);
    gc_ = XCreateGC(display_, window_, 0, nullptr);

    use_shm_ = XShmQueryExtension(display_) == True;
    if (!CreateImage(width, height)) {
      return false;
    }
    XFlush(display_);
    return true;
  }

  // ShellSurface:
  int fd() const override { return ConnectionNumber(display_); }

  void Dispatch() override {
    while (XPending(display_) > 0) {
      XEvent event;
      XNextEvent(display_, &event);
      switch (event.type) {
        case ConfigureNotify: {
          const int w = event.xconfigure.width;
          const int h = event.xconfigure.height;
          if (w > 0 && h > 0 && (w != width_ || h != height_)) {
            CreateImage(w, h);
            if (resize_callback_) {
              resize_callback_(w, h);
            }
          }
          break;
        }
        case Expose:
          if (redraw_callback_) {
            redraw_callback_();
          }
          break;
        case ClientMessage:
          if (static_cast<Atom>(event.xclient.data.l[0]) == wm_delete_) {
            closed_ = true;
          }
          break;
        default:
          break;
      }
    }
  }

  void Present(const BlinkFrame& frame) override {
    if (frame.width <= 0 || frame.height <= 0 || !frame.pixels || !image_) {
      return;
    }
    if (frame.width != width_ || frame.height != height_) {
      if (!CreateImage(frame.width, frame.height)) {
        return;
      }
    }
    const int row_bytes = width_ * 4;
    const auto* src = static_cast<const uint8_t*>(frame.pixels);
    auto* dst = reinterpret_cast<uint8_t*>(image_->data);
    for (int y = 0; y < height_; ++y) {
      memcpy(dst + static_cast<size_t>(y) * image_->bytes_per_line,
             src + static_cast<size_t>(y) * frame.stride, row_bytes);
    }
    if (use_shm_) {
      XShmPutImage(display_, window_, gc_, image_, 0, 0, 0, 0, width_, height_,
                   False);
    } else {
      XPutImage(display_, window_, gc_, image_, 0, 0, 0, 0, width_, height_);
    }
    XFlush(display_);
  }

  int width() const override { return width_; }
  int height() const override { return height_; }
  float device_scale() const override { return 1.0f; }
  bool closed() const override { return closed_; }

 private:
  bool CreateImage(int width, int height) {
    DestroyImage();
    width_ = width;
    height_ = height;
    if (use_shm_) {
      image_ = XShmCreateImage(display_, visual_, depth_, ZPixmap, nullptr,
                               &shm_info_, width, height);
      if (!image_) {
        use_shm_ = false;
      } else {
        shm_info_.shmid =
            shmget(IPC_PRIVATE,
                   static_cast<size_t>(image_->bytes_per_line) * image_->height,
                   IPC_CREAT | 0600);
        if (shm_info_.shmid < 0) {
          XDestroyImage(image_);
          image_ = nullptr;
          use_shm_ = false;
        } else {
          shm_info_.shmaddr = image_->data =
              static_cast<char*>(shmat(shm_info_.shmid, nullptr, 0));
          shm_info_.readOnly = False;
          XShmAttach(display_, &shm_info_);
          XSync(display_, False);
          // Mark for destruction once detached / process exits.
          shmctl(shm_info_.shmid, IPC_RMID, nullptr);
          shm_attached_ = true;
        }
      }
    }
    if (!image_) {
      // Plain (non-SHM) image: malloc the backing store.
      char* data = static_cast<char*>(malloc(static_cast<size_t>(width) * height * 4));
      if (!data) {
        return false;
      }
      image_ = XCreateImage(display_, visual_, depth_, ZPixmap, 0, data, width,
                            height, 32, width * 4);
      if (!image_) {
        free(data);
        return false;
      }
    }
    image_->byte_order = LSBFirst;  // x86: BGRA bytes match blink's format.
    return true;
  }

  void DestroyImage() {
    if (!image_) {
      return;
    }
    if (use_shm_ && shm_attached_) {
      XShmDetach(display_, &shm_info_);
      shmdt(shm_info_.shmaddr);
      shm_attached_ = false;
      image_->data = nullptr;  // Owned by SHM, freed above.
    }
    XDestroyImage(image_);  // Frees image_->data for the malloc'd path.
    image_ = nullptr;
  }

  Display* display_ = nullptr;
  int screen_ = 0;
  Visual* visual_ = nullptr;
  int depth_ = 0;
  Window window_ = 0;
  GC gc_ = nullptr;
  Atom wm_delete_ = 0;
  XImage* image_ = nullptr;
  XShmSegmentInfo shm_info_ = {};
  bool use_shm_ = false;
  bool shm_attached_ = false;
  int width_ = 0;
  int height_ = 0;
  bool closed_ = false;
};

}  // namespace

std::unique_ptr<ShellSurface> CreateX11Surface(const char* title,
                                               int width,
                                               int height) {
  auto surface = std::make_unique<X11Surface>();
  if (!surface->Init(title, width, height)) {
    return nullptr;
  }
  return surface;
}

}  // namespace liberation
