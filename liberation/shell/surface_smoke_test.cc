// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 5b smoke test for the windowed ShellSurface backends. Opens a real
// window (Wayland, X11 fallback), presents a solid color frame for ~0.5s while
// draining window events, and exits 0. If no display is available (headless /
// CI), prints a skip line and still exits 0 so the build target stays
// automatable. On-screen correctness is verified by eye under a real session
// (the halt signal "Wayland surface comes up blank" is checked manually).

#include <unistd.h>

#include <cstdint>
#include <iostream>
#include <vector>

#include "blink/blink.h"
#include "liberation/shell/shell_surface.h"

int main() {
  std::unique_ptr<liberation::ShellSurface> surface =
      liberation::CreateShellSurface("blink-shell (5b surface smoke)", 640, 480);
  if (!surface) {
    std::cout << "no display available; ShellSurface smoke skipped\n";
    return 0;
  }

  const int w = surface->width();
  const int h = surface->height();
  // A solid #336699 (R=0x33 G=0x66 B=0x99) frame in BGRA8888.
  std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
  for (size_t i = 0; i < pixels.size(); i += 4) {
    pixels[i + 0] = 0x99;  // B
    pixels[i + 1] = 0x66;  // G
    pixels[i + 2] = 0x33;  // R
    pixels[i + 3] = 0xFF;  // A
  }

  BlinkFrame frame = {};
  frame.struct_size = sizeof(frame);
  frame.pixels = pixels.data();
  frame.width = w;
  frame.height = h;
  frame.stride = w * 4;
  frame.format = BLINK_FORMAT_BGRA8888;

  // Present + pump for ~0.5s (≈30 frames at 60Hz).
  for (int i = 0; i < 30 && !surface->closed(); ++i) {
    surface->Present(frame);
    surface->Dispatch();
    usleep(16000);
  }

  std::cout << "ShellSurface smoke OK: presented to a " << w << "x" << h
            << " window\n";
  return 0;
}
