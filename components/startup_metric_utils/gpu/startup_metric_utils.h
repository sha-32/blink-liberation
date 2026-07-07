// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Stub. The original startup_metric_utils GPU recorder was deleted in
// Project Liberation's phase-2/3 prune of //components/. This header
// is restored as a header-only no-op so that //components/viz/service
// (which records a GPU-init timestamp during its bring-up) compiles
// and links in the liberation tree.
//
// The recorder is a single-process metrics sink in upstream Chromium;
// liberation has no metrics pipeline, so dropping the timestamp on
// the floor is the correct behavior. If a real metrics surface is
// introduced later, this is the only file to update.

#ifndef COMPONENTS_STARTUP_METRIC_UTILS_GPU_STARTUP_METRIC_UTILS_H_
#define COMPONENTS_STARTUP_METRIC_UTILS_GPU_STARTUP_METRIC_UTILS_H_

#include "base/time/time.h"

namespace startup_metric_utils {

class GpuStartupMetricRecorder final {
 public:
  void RecordGpuInitialized(base::TimeTicks /*ticks*/) {}
};

inline GpuStartupMetricRecorder& GetGpu() {
  // Trivially destructible — base::NoDestructor refuses such types,
  // and a plain function-local static is exactly the right shape.
  static GpuStartupMetricRecorder recorder;
  return recorder;
}

}  // namespace startup_metric_utils

#endif  // COMPONENTS_STARTUP_METRIC_UTILS_GPU_STARTUP_METRIC_UTILS_H_
