// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// ShellSurface factory: Wayland first, X11 fallback. See shell_surface.h.

#include "liberation/shell/shell_surface.h"

namespace liberation {

ShellSurface::ShellSurface() = default;
ShellSurface::~ShellSurface() = default;

std::unique_ptr<ShellSurface> CreateShellSurface(const char* title,
                                                 int width,
                                                 int height) {
  if (auto surface = CreateWaylandSurface(title, width, height)) {
    return surface;
  }
  if (auto surface = CreateX11Surface(title, width, height)) {
    return surface;
  }
  return nullptr;
}

}  // namespace liberation
