// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_GPU_CONTEXT_H_
#define LIBERATION_HOST_GPU_CONTEXT_H_

#include "base/memory/ref_counted.h"
#include "base/synchronization/lock.h"
#include "components/viz/common/gpu/context_provider.h"
#include "gpu/command_buffer/common/capabilities.h"
#include "gpu/command_buffer/common/context_result.h"
#include "gpu/config/gpu_feature_info.h"

namespace liberation {

// ANGLE-backed in-process GPU context provider.
//
// What this is meant to do (eventually): bring up an EGL display + GL
// context via ANGLE directly, in the host's process, with no
// //services/viz indirection, and expose it to Blink's compositor as a
// viz::ContextProvider. Blink/cc post raster + compositing work
// through the returned GLES2Interface; output goes to the surface
// owned by Phase 4.8 (surface.cc).
//
// What this is in v1 of Phase 4.5: a structurally-complete stub.
// AddRef/Release forward to base::RefCountedThreadSafe so the
// refcount contract is honored; BindToCurrentSequence succeeds
// trivially; all other accessors return null/empty. Calling
// ContextGL() / SharedImageInterface() / ContextSupport() will return
// nullptr and crash whoever dereferences them. That's fine for
// Phase 4.5 — RuntimeInit() does not yet compose the host or hand
// the engine a GpuContext to actually use. Real ANGLE/EGL wiring
// lands in a later iteration of this file, paired with Phase 4.8.
class GpuContext : public viz::ContextProvider,
                   public base::RefCountedThreadSafe<GpuContext> {
 public:
  GpuContext();

  GpuContext(const GpuContext&) = delete;
  GpuContext& operator=(const GpuContext&) = delete;

  // viz::ContextProvider — refcount.
  void AddRef() const override;
  void Release() const override;

  // viz::ContextProvider — main API. All are stub in v1.
  gpu::ContextResult BindToCurrentSequence() override;
  void AddObserver(viz::ContextLostObserver* obs) override;
  void RemoveObserver(viz::ContextLostObserver* obs) override;
  base::Lock* GetLock() override;
  viz::ContextCacheController* CacheController() override;
  gpu::ContextSupport* ContextSupport() override;
  gpu::SharedImageInterface* SharedImageInterface() override;
  const gpu::Capabilities& ContextCapabilities() const override;
  const gpu::GpuFeatureInfo& GetGpuFeatureInfo() const override;
  gpu::gles2::GLES2Interface* ContextGL() override;

 private:
  friend class base::RefCountedThreadSafe<GpuContext>;
  ~GpuContext() override;

  // Single lock honoring the ScopedContextLock contract. Once real GPU
  // work is wired through, this also guards ANGLE state.
  base::Lock lock_;

  // Returned by ContextCapabilities() / GetGpuFeatureInfo(). Empty in
  // v1; populated when ANGLE bring-up actually queries the driver.
  gpu::Capabilities capabilities_;
  gpu::GpuFeatureInfo gpu_feature_info_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_GPU_CONTEXT_H_
