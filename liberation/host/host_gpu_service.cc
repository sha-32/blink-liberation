// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/host_gpu_service.h"

#include "gpu/command_buffer/service/memory_tracking.h"
#include "gpu/command_buffer/service/scheduler.h"
#include "gpu/command_buffer/service/shared_image/shared_image_manager.h"
#include "gpu/command_buffer/service/sync_point_manager.h"

namespace liberation {

HostGpuService::HostGpuService()
    : sync_point_manager_(std::make_unique<gpu::SyncPointManager>()),
      scheduler_(
          std::make_unique<gpu::Scheduler>(sync_point_manager_.get())),
      // thread_safe=true: cc Registers backings from the raster worker thread
      // while the Display reads them on the main thread.
      shared_image_manager_(
          std::make_unique<gpu::SharedImageManager>(/*thread_safe=*/true)),
      // Null MemoryTracker: liberation does not meter GPU memory.
      memory_tracker_(std::make_unique<gpu::MemoryTypeTracker>(nullptr)) {}

HostGpuService::~HostGpuService() = default;

// static
HostGpuService& HostGpuService::Get() {
  static base::NoDestructor<HostGpuService> instance;
  return *instance;
}

}  // namespace liberation
