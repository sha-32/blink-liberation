// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/gpu_context.h"

namespace liberation {

GpuContext::GpuContext() = default;
GpuContext::~GpuContext() = default;

void GpuContext::AddRef() const {
  base::RefCountedThreadSafe<GpuContext>::AddRef();
}

void GpuContext::Release() const {
  base::RefCountedThreadSafe<GpuContext>::Release();
}

gpu::ContextResult GpuContext::BindToCurrentSequence() {
  // v1 stub: nothing to bind yet. Real ANGLE bring-up replaces this.
  return gpu::ContextResult::kSuccess;
}

void GpuContext::AddObserver(viz::ContextLostObserver*) {
  // No context to lose in v1.
}

void GpuContext::RemoveObserver(viz::ContextLostObserver*) {
  // Mirror of AddObserver.
}

base::Lock* GpuContext::GetLock() {
  return &lock_;
}

viz::ContextCacheController* GpuContext::CacheController() {
  return nullptr;
}

gpu::ContextSupport* GpuContext::ContextSupport() {
  return nullptr;
}

gpu::SharedImageInterface* GpuContext::SharedImageInterface() {
  return nullptr;
}

const gpu::Capabilities& GpuContext::ContextCapabilities() const {
  return capabilities_;
}

const gpu::GpuFeatureInfo& GpuContext::GetGpuFeatureInfo() const {
  return gpu_feature_info_;
}

gpu::gles2::GLES2Interface* GpuContext::ContextGL() {
  return nullptr;
}

}  // namespace liberation
