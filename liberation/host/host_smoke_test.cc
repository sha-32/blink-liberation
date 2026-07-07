// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Internal smoke test: bring the engine up via liberation::RuntimeInit()
// and exit. Not a gtest — the binary just runs and returns. If RuntimeInit
// crashes, the process exits non-zero; if it returns, init succeeded.
// Phase 4.6 exit gate per PHASES.md.

#include "liberation/host/runtime_init.h"

int main(int /*argc*/, char** /*argv*/) {
  liberation::RuntimeInit();
  return 0;
}
