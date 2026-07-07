// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SOFTWARE_SHARED_IMAGE_INTERFACE_H_
#define LIBERATION_HOST_SOFTWARE_SHARED_IMAGE_INTERFACE_H_

#include <atomic>
#include <map>
#include <memory>

#include "base/memory/raw_ptr.h"
#include "base/synchronization/lock.h"
#include "base/thread_annotations.h"
#include "gpu/command_buffer/client/shared_image_interface.h"
#include "gpu/command_buffer/common/mailbox.h"
#include "gpu/command_buffer/common/shared_image_capabilities.h"
#include "gpu/command_buffer/service/shared_image/shared_memory_image_backing_factory.h"

namespace gpu {
class MemoryTypeTracker;
class SharedImageManager;
class SharedImageRepresentationFactoryRef;
}  // namespace gpu

namespace liberation {

// SharedImageInterface implementation for liberation/host's headless,
// software-only compositor stack. cc requires every LayerTreeFrameSink
// to hand it a non-null SharedImageInterface even in software mode —
// the software-raster path uses CreateSharedImageForSoftwareCompositor
// to allocate CPU-mappable shared-bitmap tile buffers and issues sync
// tokens through the SII.
//
// Why a custom subclass and not gpu::TestSharedImageInterface:
// - TestSharedImageInterface is "test_support" and pulls //testing/gtest
//   into liberation_host. It also mocks methods it never expects to be
//   called — production behavior should NOTREACHED, not silently no-op.
// - SharedImageInterfaceInProcessBase requires a real gpu::SharedImage-
//   Factory and GPU-thread plumbing, which liberation explicitly does
//   not have.
//
// What's implemented:
// - CreateSharedImageForSoftwareCompositor — allocates a shared-memory
//   region via the protected base helper and wraps it as a Client-
//   SharedImage. This is the path cc's software ZeroCopyRasterBuffer-
//   Provider takes. When constructed with a SharedImageManager, it ALSO
//   registers a gpu::SharedMemoryImageBacking over the same region so the
//   host's viz::Display (DisplayResourceProviderSoftware) can read back the
//   tile pixels cc rasters — without this, drawing a TileQuad (any page with
//   real content) CHECK-fails in SharedImageManager::ProduceMemory. The
//   manager/tracker come from HostGpuService and are shared with the Display.
// - GenUnverifiedSyncToken / GenVerifiedSyncToken — issue monotonic
//   tokens off a process-wide counter. Sync tokens never block in
//   software because raster runs synchronously on the worker thread.
// - VerifySyncToken / CanVerifySyncToken / VerifyFlush — trivially
//   satisfy the contract.
// - WaitSyncToken — no-op (everything is synchronous in our path).
// - DestroySharedImage(2 overloads) — drops the tracked mailbox.
// - UpdateSharedImage(2 overloads) — no-op (CPU buffer is already
//   live; nothing to upload).
// - GetCapabilities — defaults that say "software, no GPU features".
// - IsLost / GpuChannelLostObserver — never lost, no observers.
//
// What's NOTREACHED:
// - Every other CreateSharedImage variant (GPU-only paths).
// - CreateSharedImageForMLTensor.
// - ImportSharedImage (cross-process exports — single-process here).
// - SharedImagePool create/destroy (cc doesn't reach this for the
//   software path Phase 4.8 exercises; can be filled in later).
//
// Construction is gated behind a friend declaration in
// gpu/command_buffer/client/shared_image_interface.h — see the comment
// there for the rationale.
class SoftwareSharedImageInterface final : public gpu::SharedImageInterface {
 public:
  // When `shared_image_manager` is non-null, each software image created here
  // also gets a SharedMemoryImageBacking registered into it (keyed by mailbox)
  // so viz::Display can read it back; `memory_tracker` is the tracker passed to
  // SharedImageManager::Register. Both are owned by HostGpuService and must
  // outlive this interface. Passing null for both keeps the legacy "create a
  // mapping, register nothing" behavior (used where no Display reads the
  // images, e.g. the 4.8 surface smoke test).
  explicit SoftwareSharedImageInterface(
      gpu::SharedImageManager* shared_image_manager = nullptr,
      gpu::MemoryTypeTracker* memory_tracker = nullptr);

  SoftwareSharedImageInterface(const SoftwareSharedImageInterface&) = delete;
  SoftwareSharedImageInterface& operator=(const SoftwareSharedImageInterface&) =
      delete;

  using gpu::SharedImageInterface::CreateSharedImage;

  // gpu::SharedImageInterface — implemented (software path).
  scoped_refptr<gpu::ClientSharedImage> CreateSharedImageForSoftwareCompositor(
      const gpu::SharedImageInfo& si_info) override;

  void UpdateSharedImage(const gpu::SyncToken& sync_token,
                         const gpu::Mailbox& mailbox) override;
  void UpdateSharedImage(const gpu::SyncToken& sync_token,
                         std::unique_ptr<gfx::GpuFence> acquire_fence,
                         const gpu::Mailbox& mailbox) override;

  void DestroySharedImage(const gpu::SyncToken& sync_token,
                          const gpu::Mailbox& mailbox) override;
  void DestroySharedImage(
      const gpu::SyncToken& sync_token,
      scoped_refptr<gpu::ClientSharedImage> client_shared_image) override;

  gpu::SyncToken GenUnverifiedSyncToken() override;
  gpu::SyncToken GenVerifiedSyncToken() override;
  void VerifySyncToken(gpu::SyncToken& sync_token) override;
  bool CanVerifySyncToken(const gpu::SyncToken& sync_token) override;
  void VerifyFlush() override;
  void WaitSyncToken(const gpu::SyncToken& sync_token) override;

  const gpu::SharedImageCapabilities& GetCapabilities() override;

  bool IsLost() const override;
  bool AddGpuChannelLostObserver(gpu::GpuChannelLostObserver* observer) override;
  void RemoveGpuChannelLostObserver(
      gpu::GpuChannelLostObserver* observer) override;

  // gpu::SharedImageInterface — NOTREACHED (GPU-only or unused-by-Phase-4.8).
  scoped_refptr<gpu::ClientSharedImage> CreateSharedImage(
      const gpu::SharedImageInfo& si_info,
      gpu::SurfaceHandle surface_handle,
      std::optional<gpu::SharedImagePoolId> pool_id) override;
  scoped_refptr<gpu::ClientSharedImage> CreateSharedImage(
      const gpu::SharedImageInfo& si_info,
      base::span<const uint8_t> pixel_data) override;
  scoped_refptr<gpu::ClientSharedImage> CreateSharedImage(
      const gpu::SharedImageInfo& si_info,
      gpu::SurfaceHandle surface_handle,
      gfx::BufferUsage buffer_usage,
      std::optional<gpu::SharedImagePoolId> pool_id) override;
  scoped_refptr<gpu::ClientSharedImage> CreateSharedImage(
      const gpu::SharedImageInfo& si_info,
      gpu::SurfaceHandle surface_handle,
      gfx::BufferUsage buffer_usage,
      gfx::GpuMemoryBufferHandle buffer_handle) override;
  scoped_refptr<gpu::ClientSharedImage> CreateSharedImage(
      const gpu::SharedImageInfo& si_info,
      gfx::GpuMemoryBufferHandle buffer_handle) override;
  scoped_refptr<gpu::ClientSharedImage> CreateSharedImageForMLTensor(
      std::string debug_label,
      viz::SharedImageFormat format,
      const gfx::Size& size,
      gpu::SharedImageUsageSet usage) override;
  scoped_refptr<gpu::ClientSharedImage> ImportSharedImage(
      gpu::ExportedSharedImage exported_shared_image) override;

 private:
  ~SoftwareSharedImageInterface() override;

  gpu::SyncToken MakeSyncToken();

  // viz GPU-service handles for the read-back path. Null => no backing is
  // registered (legacy behavior). Owned by HostGpuService (process lifetime).
  raw_ptr<gpu::SharedImageManager> shared_image_manager_;
  raw_ptr<gpu::MemoryTypeTracker> memory_tracker_;

  // Builds the SharedMemoryImageBacking that shares cc's raster region.
  gpu::SharedMemoryImageBackingFactory backing_factory_;

  // Holds the manager registration ref for each live software image, keyed by
  // mailbox. Erasing an entry unregisters the backing. Guarded because
  // CreateSharedImageForSoftwareCompositor runs on cc's raster worker thread
  // while DestroySharedImage may run on the main thread.
  base::Lock lock_;
  std::map<gpu::Mailbox,
           std::unique_ptr<gpu::SharedImageRepresentationFactoryRef>>
      registered_ GUARDED_BY(lock_);

  // Monotonic release counter. The base SyncToken contract requires
  // monotonic release_id values per (namespace, command_buffer_id);
  // we use one fixed pair (GPU_IO + kSharedImageInterface route id) so
  // a single counter suffices.
  std::atomic<uint64_t> next_release_id_{1};

  // Constructed lazily on first GetCapabilities() call. Default-init
  // is the right thing — every capability bit is "false" (no GPU,
  // no overlay, no scanout).
  gpu::SharedImageCapabilities capabilities_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SOFTWARE_SHARED_IMAGE_INTERFACE_H_
