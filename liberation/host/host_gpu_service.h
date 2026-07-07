// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_HOST_GPU_SERVICE_H_
#define LIBERATION_HOST_HOST_GPU_SERVICE_H_

#include <memory>

#include "base/no_destructor.h"

namespace gpu {
class MemoryTypeTracker;
class Scheduler;
class SharedImageManager;
class SyncPointManager;
}  // namespace gpu

namespace liberation {

// Process-global, software-only stand-in for the GPU service that
// //services/viz + the GPU process used to provide before the Phase-3 carve.
// The headless host's software compositor still needs three of its pieces so
// that a page with tile/text content (a viz TileQuad, backed by a software
// SharedImage) can be read back by viz::Display's
// DisplayResourceProviderSoftware:
//
//   - SyncPointManager + Scheduler: DisplayResourceProviderSoftware wraps the
//     resource's sync token in a gpu::BlockingSequenceRunner(scheduler) before
//     reading. The host SharedImageInterface mints tokens with no registered
//     SyncPointClientState, so SyncPointManager::Wait() returns false (the
//     token is treated as already-released) and the runner never blocks.
//   - SharedImageManager (thread-safe): SoftwareSharedImageInterface Registers
//     a SharedMemoryImageBacking per software image on cc's raster worker
//     thread; the Display ProduceMemory()s it on the main thread. One shared,
//     thread-safe manager bridges the two.
//
// There is exactly one instance, created on first use and never destroyed
// (base::NoDestructor), mirroring the singleton lifetime of the old GPU
// process. Software only: no GL/Vulkan/Dawn, no GPU channel. All accessors are
// thread-safe to read (the pointers are fixed for the process lifetime); the
// pointed-to SharedImageManager is itself thread-safe.
class HostGpuService {
 public:
  static HostGpuService& Get();

  HostGpuService(const HostGpuService&) = delete;
  HostGpuService& operator=(const HostGpuService&) = delete;

  gpu::SyncPointManager* sync_point_manager() {
    return sync_point_manager_.get();
  }
  gpu::Scheduler* scheduler() { return scheduler_.get(); }
  gpu::SharedImageManager* shared_image_manager() {
    return shared_image_manager_.get();
  }
  gpu::MemoryTypeTracker* memory_tracker() { return memory_tracker_.get(); }

 private:
  friend class base::NoDestructor<HostGpuService>;
  HostGpuService();
  ~HostGpuService();

  std::unique_ptr<gpu::SyncPointManager> sync_point_manager_;
  std::unique_ptr<gpu::Scheduler> scheduler_;
  std::unique_ptr<gpu::SharedImageManager> shared_image_manager_;
  std::unique_ptr<gpu::MemoryTypeTracker> memory_tracker_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_HOST_GPU_SERVICE_H_
