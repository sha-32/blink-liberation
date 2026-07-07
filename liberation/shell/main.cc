// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// blink-shell — the Project Liberation reference embedder. A one-window URL
// renderer that drives the liberated Blink engine through the public C API
// (blink/blink.h) ONLY, presenting to a native window via a ShellSurface
// (Wayland primary, X11 fallback).
//
//   blink-shell [--no-sandbox] [--screenshot=PATH] [URL]
//
//   --version        print the engine version and exit.
//   --no-sandbox     accepted for compatibility; the host never sandboxes.
//   --screenshot=P   after the first load, capture a PNG to P and exit (a
//                    headless-friendly self-check / screenshotter).
//   URL              page to load (default about:blank).
//
// Single-threaded: the window's display fd is watched on the engine's main
// thread (a MessagePumpType::IO loop set up by the host's RuntimeInit, reached
// via blink_context_new); when it signals readable the window drains its
// events. Composites are driven on load-finished, resize, and expose.

#include <iostream>
#include <memory>
#include <string>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/message_loop/message_pump_for_io.h"
#include "base/task/current_thread.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "blink/blink.h"
#include "liberation/shell/shell_surface.h"

namespace {

// Shared, main-thread-only state threaded through the API callbacks.
struct ShellState {
  raw_ptr<BlinkContext> context = nullptr;
  raw_ptr<BlinkView> view = nullptr;
  raw_ptr<BlinkSurface> surface = nullptr;
  raw_ptr<liberation::ShellSurface> window = nullptr;
  std::string screenshot_path;
  bool screenshot_done = false;
};

// Drains window events when the display fd is readable, and quits the loop when
// the window is closed.
class WindowWatcher : public base::MessagePumpForIO::FdWatcher {
 public:
  WindowWatcher(liberation::ShellSurface* window, BlinkContext* context);
  ~WindowWatcher() override;

  void OnFileCanReadWithoutBlocking(int fd) override;
  void OnFileCanWriteWithoutBlocking(int fd) override {}

 private:
  raw_ptr<liberation::ShellSurface> window_;
  raw_ptr<BlinkContext> context_;
};

WindowWatcher::WindowWatcher(liberation::ShellSurface* window,
                             BlinkContext* context)
    : window_(window), context_(context) {}
WindowWatcher::~WindowWatcher() = default;

void WindowWatcher::OnFileCanReadWithoutBlocking(int /*fd*/) {
  window_->Dispatch();
  if (window_->closed()) {
    blink_context_quit(context_, 0);
  }
}

void OnDidFinishLoad(void* user_data, const char* /*url*/) {
  auto* state = static_cast<ShellState*>(user_data);
  blink_view_present(state->view);
  if (!state->screenshot_path.empty() && !state->screenshot_done) {
    state->screenshot_done = true;
    // The composited frame lands a turn or two after present(); give it a beat,
    // then capture and quit.
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, base::BindOnce(
                       [](ShellState* s) {
                         if (blink_view_capture_png(
                                 s->view, s->screenshot_path.c_str())) {
                           std::cout << "blink-shell: wrote screenshot to "
                                     << s->screenshot_path << "\n";
                         } else {
                           std::cerr << "blink-shell: screenshot failed\n";
                         }
                         blink_context_quit(s->context, 0);
                       },
                       state),
        base::Milliseconds(250));
  }
}

}  // namespace

int main(int argc, char** argv) {
  base::CommandLine::Init(argc, argv);
  base::CommandLine* cmd = base::CommandLine::ForCurrentProcess();

  if (cmd->HasSwitch("version")) {
    std::cout << "blink-shell " << blink_version_string() << "\n";
    return 0;
  }
  // --no-sandbox is accepted (the host never sandboxes); nothing to do.

  const base::CommandLine::StringVector args = cmd->GetArgs();
  const std::string url = args.empty() ? "about:blank" : args[0];

  BlinkContextOptions context_options = {};
  context_options.struct_size = sizeof(context_options);
  BlinkContext* context = blink_context_new(&context_options);
  if (!context) {
    std::cerr << "blink-shell: failed to initialize the engine\n";
    return 1;
  }

  std::unique_ptr<liberation::ShellSurface> window =
      liberation::CreateShellSurface("blink-shell", 1024, 768);
  if (!window) {
    std::cerr << "blink-shell: no display available (need Wayland or X11)\n";
    blink_context_delete(context);
    return 1;
  }

  BlinkSurfaceConfig surface_config = {};
  surface_config.struct_size = sizeof(surface_config);
  surface_config.width = window->width();
  surface_config.height = window->height();
  surface_config.device_scale = window->device_scale();
  surface_config.user_data = window.get();
  surface_config.present = &liberation::ShellSurface::PresentThunk;
  BlinkSurface* surface = blink_surface_create(&surface_config);

  BlinkViewOptions view_options = {};
  view_options.struct_size = sizeof(view_options);
  view_options.width = window->width();
  view_options.height = window->height();
  view_options.device_scale = window->device_scale();
  BlinkView* view = blink_view_new(context, &view_options);

  ShellState state;
  state.context = context;
  state.view = view;
  state.surface = surface;
  state.window = window.get();
  state.screenshot_path = cmd->GetSwitchValueASCII("screenshot");

  BlinkNavigationDelegate delegate = {};
  delegate.struct_size = sizeof(delegate);
  delegate.user_data = &state;
  delegate.did_finish_load = &OnDidFinishLoad;
  blink_view_set_navigation_delegate(view, &delegate);

  // Re-present on window resize / expose.
  window->set_resize_callback([&state](int w, int h) {
    blink_surface_resize(state.surface, w, h, 1.0f);
    blink_view_resize(state.view, w, h, 1.0f);
    blink_view_present(state.view);
  });
  window->set_redraw_callback([&state]() { blink_view_present(state.view); });

  blink_view_attach_surface(view, surface);
  blink_view_load_url(view, url.c_str());

  // Fold the window's display fd into the engine's IO main loop.
  WindowWatcher watcher(window.get(), context);
  base::MessagePumpForIO::FdWatchController controller(FROM_HERE);
  if (!base::CurrentIOThread::Get()->WatchFileDescriptor(
          window->fd(), /*persistent=*/true,
          base::MessagePumpForIO::WATCH_READ, &controller, &watcher)) {
    std::cerr << "blink-shell: failed to watch the display fd\n";
    blink_view_delete(view);
    blink_surface_delete(surface);
    window.reset();
    blink_context_delete(context);
    return 1;
  }

  const int exit_code = blink_context_run(context);

  // Stop watching before the window (and its fd) is destroyed — the
  // FdWatchController's destructor would otherwise epoll_ctl(DEL) a closed fd
  // and DCHECK on EBADF.
  controller.StopWatchingFileDescriptor();

  blink_view_delete(view);
  blink_surface_delete(surface);
  window.reset();
  blink_context_delete(context);
  return exit_code;
}
