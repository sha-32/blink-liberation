// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/view/code_cache_host.h"

#include <utility>

#include "base/no_destructor.h"
#include "base/time/time.h"
#include "components/persistent_cache/pending_backend.h"
#include "url/gurl.h"

namespace liberation {

CodeCacheHost::CodeCacheHost() = default;
CodeCacheHost::~CodeCacheHost() = default;

void CodeCacheHost::Bind(
    mojo::PendingReceiver<blink::mojom::CodeCacheHost> receiver) {
  receivers_.Add(this, std::move(receiver));
}

void CodeCacheHost::GetPendingBackend(blink::mojom::CodeCacheType /*cache_type*/,
                                      GetPendingBackendCallback callback) {
  // No persistent-cache backend: report none.
  std::move(callback).Run(std::nullopt);
}

void CodeCacheHost::DidGenerateCacheableMetadata(
    blink::mojom::CodeCacheType /*cache_type*/,
    const GURL& /*url*/,
    base::Time /*expected_response_time*/,
    mojo_base::BigBuffer /*data*/) {
  // No on-disk code cache; accept and drop.
}

void CodeCacheHost::DidGenerateSourceKeyedCacheableMetadata(
    const std::vector<uint8_t>& /*script_hash*/,
    mojo_base::BigBuffer /*data*/) {
  // No on-disk code cache; accept and drop.
}

void CodeCacheHost::FetchCachedCode(blink::mojom::CodeCacheType /*cache_type*/,
                                    const GURL& /*url*/,
                                    FetchCachedCodeCallback callback) {
  // Report "no cached code": an empty buffer with a null response time tells
  // Blink to compile from source. Replying promptly is what unblocks the
  // deferred script body (and the load event).
  std::move(callback).Run(base::Time(), mojo_base::BigBuffer());
}

void CodeCacheHost::ClearCodeCacheEntry(
    blink::mojom::CodeCacheType /*cache_type*/,
    const GURL& /*url*/) {
  // Nothing stored to clear.
}

void CodeCacheHost::DidGenerateCacheableMetadataInCacheStorage(
    const GURL& /*url*/,
    base::Time /*expected_response_time*/,
    mojo_base::BigBuffer /*data*/,
    const std::string& /*cache_storage_cache_name*/) {
  // CacheStorage-keyed code cache unsupported; accept and drop.
}

CodeCacheHost& GetCodeCacheHost() {
  static base::NoDestructor<CodeCacheHost> instance;
  return *instance;
}

}  // namespace liberation
