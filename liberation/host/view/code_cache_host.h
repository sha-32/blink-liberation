// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_VIEW_CODE_CACHE_HOST_H_
#define LIBERATION_HOST_VIEW_CODE_CACHE_HOST_H_

#include <cstdint>
#include <string>
#include <vector>

#include "mojo/public/cpp/base/big_buffer.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "third_party/blink/public/mojom/loader/code_cache.mojom.h"

class GURL;

namespace liberation {

// Minimal browser-side blink.mojom.CodeCacheHost.
//
// Before executing a classic <script>/module script (or compiling a wasm
// module), Blink asks the browser for any cached V8 bytecode and DEFERS the
// resource's body until the reply arrives (ResourceLoader -> CodeCacheFetcher,
// gated on RequestDestination::kScript). The host keeps no on-disk bytecode
// cache, so FetchCachedCode always reports "no entry" (an empty buffer / null
// time), which tells Blink to compile from source and lets the script — and the
// document's load event — proceed; the DidGenerate* stores are accepted and
// dropped.
//
// Without this service the frame's BrowserInterfaceBroker is the empty broker,
// which drops the CodeCacheHost receiver; FetchCachedCode's reply never comes
// and an external <script src> hangs the parser forever (Phase 4.13d blocker
// #3). A render-blocking stylesheet does NOT code-cache (destination kStyle),
// which is why subresource loads worked before this (Phase 4.13b). The on-disk
// code cache itself is a pure perf optimization deferred past v1.
class CodeCacheHost : public blink::mojom::CodeCacheHost {
 public:
  CodeCacheHost();
  ~CodeCacheHost() override;
  CodeCacheHost(const CodeCacheHost&) = delete;
  CodeCacheHost& operator=(const CodeCacheHost&) = delete;

  void Bind(mojo::PendingReceiver<blink::mojom::CodeCacheHost> receiver);

  // blink::mojom::CodeCacheHost:
  void GetPendingBackend(blink::mojom::CodeCacheType cache_type,
                         GetPendingBackendCallback callback) override;
  void DidGenerateCacheableMetadata(blink::mojom::CodeCacheType cache_type,
                                    const GURL& url,
                                    base::Time expected_response_time,
                                    mojo_base::BigBuffer data) override;
  void DidGenerateSourceKeyedCacheableMetadata(
      const std::vector<uint8_t>& script_hash,
      mojo_base::BigBuffer data) override;
  void FetchCachedCode(blink::mojom::CodeCacheType cache_type,
                       const GURL& url,
                       FetchCachedCodeCallback callback) override;
  void ClearCodeCacheEntry(blink::mojom::CodeCacheType cache_type,
                           const GURL& url) override;
  void DidGenerateCacheableMetadataInCacheStorage(
      const GURL& url,
      base::Time expected_response_time,
      mojo_base::BigBuffer data,
      const std::string& cache_storage_cache_name) override;

 private:
  mojo::ReceiverSet<blink::mojom::CodeCacheHost> receivers_;
};

// Process-global instance. Stateless (an empty cache), so one instance serves
// every frame; bound through the frame's BrowserInterfaceBroker in View.
CodeCacheHost& GetCodeCacheHost();

}  // namespace liberation

#endif  // LIBERATION_HOST_VIEW_CODE_CACHE_HOST_H_
