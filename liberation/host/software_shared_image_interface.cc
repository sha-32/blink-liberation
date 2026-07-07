// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/software_shared_image_interface.h"

#include <utility>

#include "base/notreached.h"
#include "gpu/command_buffer/client/client_shared_image.h"
#include "gpu/command_buffer/common/command_buffer_id.h"
#include "gpu/command_buffer/common/constants.h"
#include "gpu/command_buffer/common/mailbox.h"
#include "gpu/command_buffer/common/shared_image_usage.h"
#include "gpu/command_buffer/common/sync_token.h"
#include "gpu/command_buffer/service/shared_image/shared_image_backing.h"
#include "gpu/command_buffer/service/shared_image/shared_image_manager.h"
#include "gpu/command_buffer/service/shared_image/shared_image_representation.h"
#include "gpu/ipc/common/command_buffer_id.h"
#include "ui/gfx/gpu_fence.h"
#include "ui/gfx/gpu_memory_buffer_handle.h"

namespace liberation {

SoftwareSharedImageInterface::SoftwareSharedImageInterface(
    gpu::SharedImageManager* shared_image_manager,
    gpu::MemoryTypeTracker* memory_tracker)
    : shared_image_manager_(shared_image_manager),
      memory_tracker_(memory_tracker) {}

SoftwareSharedImageInterface::~SoftwareSharedImageInterface() = default;

gpu::SyncToken SoftwareSharedImageInterface::MakeSyncToken() {
  // Single-process, single-namespace token issuance. The release_id
  // must be monotonic per (namespace, command_buffer_id) pair, so
  // one atomic counter is enough. Tokens are immediately considered
  // released because raster runs synchronously on the worker thread.
  return gpu::SyncToken(
      gpu::CommandBufferNamespace::GPU_IO,
      gpu::CommandBufferId::FromUnsafeValue(static_cast<uint64_t>(
          gpu::GpuChannelReservedRoutes::kSharedImageInterface)),
      next_release_id_.fetch_add(1, std::memory_order_relaxed));
}

scoped_refptr<gpu::ClientSharedImage>
SoftwareSharedImageInterface::CreateSharedImageForSoftwareCompositor(
    const gpu::SharedImageInfo& si_info) {
  // The base class provides this helper that allocates a writable
  // shared-memory region from si_info, populates `mapping` with a
  // live CPU mapping, and stores the corresponding shared-memory
  // handle in `handle`. cc reads the pixel data through `mapping`
  // (carried by the returned ClientSharedImage).
  base::WritableSharedMemoryMapping mapping;
  gfx::GpuMemoryBufferHandle handle;
  CreateSharedMemoryRegionFromSIInfo(si_info, mapping, handle);

  gpu::Mailbox mailbox = gpu::Mailbox::Generate();

  // Register a software backing over the SAME shared-memory region so the
  // host's viz::Display (DisplayResourceProviderSoftware) can read the pixels
  // cc rasters into `mapping`. The factory's SharedMemoryRegionWrapper makes
  // its own mapping of the region carried by `handle`; both that mapping and
  // `mapping` outlive `handle` (POSIX shared-memory mappings keep the object
  // alive), so cc writes and the Display reads see the same bytes. Skipped
  // when no manager is wired (legacy surface-smoke path: nothing reads back).
  if (shared_image_manager_) {
    std::unique_ptr<gpu::SharedImageBacking> backing =
        backing_factory_.CreateSharedImage(
            mailbox, si_info.format, si_info.size, si_info.color_space,
            si_info.surface_origin, si_info.alpha_type, si_info.usage,
            si_info.debug_label, /*is_thread_safe=*/false, std::move(handle));
    if (backing) {
      base::AutoLock auto_lock(lock_);
      registered_[mailbox] = shared_image_manager_->Register(
          std::move(backing), memory_tracker_);
    }
  }

  return base::MakeRefCounted<gpu::ClientSharedImage>(
      mailbox, si_info, MakeSyncToken(), holder_, std::move(mapping));
}

void SoftwareSharedImageInterface::UpdateSharedImage(
    const gpu::SyncToken& /*sync_token*/,
    const gpu::Mailbox& /*mailbox*/) {
  // No-op. The compositor wrote pixels directly into the CPU mapping;
  // there is no GPU upload step in the software path.
}

void SoftwareSharedImageInterface::UpdateSharedImage(
    const gpu::SyncToken& /*sync_token*/,
    std::unique_ptr<gfx::GpuFence> /*acquire_fence*/,
    const gpu::Mailbox& /*mailbox*/) {
  // Same as above; fence is irrelevant for CPU buffers.
}

void SoftwareSharedImageInterface::DestroySharedImage(
    const gpu::SyncToken& /*sync_token*/,
    const gpu::Mailbox& mailbox) {
  // Drop the manager registration ref (unregisters the backing). The Client-
  // SharedImage's own region/mapping is released by its dtor. A no-op if we
  // never registered a backing for this mailbox (no manager wired).
  base::AutoLock auto_lock(lock_);
  registered_.erase(mailbox);
}

void SoftwareSharedImageInterface::DestroySharedImage(
    const gpu::SyncToken& sync_token,
    scoped_refptr<gpu::ClientSharedImage> client_shared_image) {
  CHECK(client_shared_image->HasOneRef());
  {
    base::AutoLock auto_lock(lock_);
    registered_.erase(client_shared_image->mailbox());
  }
  client_shared_image->UpdateDestructionSyncToken(sync_token);
}

gpu::SyncToken SoftwareSharedImageInterface::GenUnverifiedSyncToken() {
  return MakeSyncToken();
}

gpu::SyncToken SoftwareSharedImageInterface::GenVerifiedSyncToken() {
  gpu::SyncToken token = MakeSyncToken();
  token.SetVerifyFlush();
  return token;
}

void SoftwareSharedImageInterface::VerifySyncToken(gpu::SyncToken& sync_token) {
  sync_token.SetVerifyFlush();
}

bool SoftwareSharedImageInterface::CanVerifySyncToken(
    const gpu::SyncToken& /*sync_token*/) {
  return true;
}

void SoftwareSharedImageInterface::VerifyFlush() {
  // Nothing to flush; everything is synchronous.
}

void SoftwareSharedImageInterface::WaitSyncToken(
    const gpu::SyncToken& /*sync_token*/) {
  // No GPU work to wait on. Sync tokens issued here are released as
  // soon as they're created — the wait is a no-op.
}

const gpu::SharedImageCapabilities&
SoftwareSharedImageInterface::GetCapabilities() {
  // Default-constructed: every "supports X" is false. cc treats this
  // as "software-only, no overlays, no scanout, no GPU memory buffers"
  // which is exactly what liberation provides.
  return capabilities_;
}

bool SoftwareSharedImageInterface::IsLost() const {
  return false;
}

bool SoftwareSharedImageInterface::AddGpuChannelLostObserver(
    gpu::GpuChannelLostObserver* /*observer*/) {
  // No GPU channel to lose; observer registration succeeds trivially
  // and we never call back.
  return true;
}

void SoftwareSharedImageInterface::RemoveGpuChannelLostObserver(
    gpu::GpuChannelLostObserver* /*observer*/) {}

// ---- NOTREACHED paths (GPU-only / unused by Phase 4.8) -----------------

scoped_refptr<gpu::ClientSharedImage>
SoftwareSharedImageInterface::CreateSharedImage(
    const gpu::SharedImageInfo& /*si_info*/,
    gpu::SurfaceHandle /*surface_handle*/,
    std::optional<gpu::SharedImagePoolId> /*pool_id*/) {
  NOTREACHED() << "GPU CreateSharedImage on software-only liberation SII";
}

scoped_refptr<gpu::ClientSharedImage>
SoftwareSharedImageInterface::CreateSharedImage(
    const gpu::SharedImageInfo& /*si_info*/,
    base::span<const uint8_t> /*pixel_data*/) {
  NOTREACHED() << "GPU CreateSharedImage on software-only liberation SII";
}

scoped_refptr<gpu::ClientSharedImage>
SoftwareSharedImageInterface::CreateSharedImage(
    const gpu::SharedImageInfo& /*si_info*/,
    gpu::SurfaceHandle /*surface_handle*/,
    gfx::BufferUsage /*buffer_usage*/,
    std::optional<gpu::SharedImagePoolId> /*pool_id*/) {
  NOTREACHED() << "GPU CreateSharedImage on software-only liberation SII";
}

scoped_refptr<gpu::ClientSharedImage>
SoftwareSharedImageInterface::CreateSharedImage(
    const gpu::SharedImageInfo& /*si_info*/,
    gpu::SurfaceHandle /*surface_handle*/,
    gfx::BufferUsage /*buffer_usage*/,
    gfx::GpuMemoryBufferHandle /*buffer_handle*/) {
  NOTREACHED() << "GPU CreateSharedImage on software-only liberation SII";
}

scoped_refptr<gpu::ClientSharedImage>
SoftwareSharedImageInterface::CreateSharedImage(
    const gpu::SharedImageInfo& /*si_info*/,
    gfx::GpuMemoryBufferHandle /*buffer_handle*/) {
  NOTREACHED() << "GPU CreateSharedImage on software-only liberation SII";
}

scoped_refptr<gpu::ClientSharedImage>
SoftwareSharedImageInterface::CreateSharedImageForMLTensor(
    std::string /*debug_label*/,
    viz::SharedImageFormat /*format*/,
    const gfx::Size& /*size*/,
    gpu::SharedImageUsageSet /*usage*/) {
  NOTREACHED() << "MLTensor SharedImage on software-only liberation SII";
}

scoped_refptr<gpu::ClientSharedImage>
SoftwareSharedImageInterface::ImportSharedImage(
    gpu::ExportedSharedImage /*exported_shared_image*/) {
  // Cross-process import; liberation is single-process. If a future
  // call site reaches here, that's a bug in the caller (or a sign
  // that we need a real impl).
  NOTREACHED() << "ImportSharedImage on single-process liberation SII";
}

}  // namespace liberation
