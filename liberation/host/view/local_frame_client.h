// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_VIEW_LOCAL_FRAME_CLIENT_H_
#define LIBERATION_HOST_VIEW_LOCAL_FRAME_CLIENT_H_

#include <memory>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "liberation/host/view/navigation_associated_interfaces.h"
#include "third_party/blink/public/web/web_local_frame_client.h"

namespace network {
class SharedURLLoaderFactory;
}

namespace blink {
class AssociatedInterfaceProvider;
class WebNavigationControl;
}

namespace liberation {

// The renderer-side adapter Blink calls back into for a main frame — the
// "LocalFrameClient adapter" deferred across Phases 4.10–4.12. blink's
// WebLocalFrameClient has ~113 methods but none are pure-virtual; Phase 4.13a
// overrides only what a static document load needs (bind + load-finished
// signal). 4.13b wires the URLLoaderFactory for real network loads.
class LocalFrameClient : public blink::WebLocalFrameClient {
 public:
  LocalFrameClient();
  ~LocalFrameClient() override;

  LocalFrameClient(const LocalFrameClient&) = delete;
  LocalFrameClient& operator=(const LocalFrameClient&) = delete;

  // blink::WebLocalFrameClient:
  void BindToFrame(blink::WebNavigationControl* frame) override;
  void DidFinishLoad() override;
  void DidStopLoading() override;
  scoped_refptr<network::SharedURLLoaderFactory> GetURLLoaderFactory() override;
  blink::AssociatedInterfaceProvider* GetRemoteNavigationAssociatedInterfaces()
      override;

  // The nav-control handle Blink hands us at frame creation; used to drive
  // CommitNavigation (WebLocalFrame itself doesn't expose it).
  blink::WebNavigationControl* navigation_control() {
    return navigation_control_;
  }

  bool did_finish_load() const { return did_finish_load_; }

  // Run once when DidFinishLoad fires (a smoke test sets a RunLoop quit here).
  void set_load_closure(base::OnceClosure closure) {
    load_closure_ = std::move(closure);
  }

  // The factory Blink uses for subresource loads (Phase 4.13b). Wraps the
  // host's network::mojom::URLLoaderFactory. Must be set before a load that
  // has subresources.
  void set_url_loader_factory(
      scoped_refptr<network::SharedURLLoaderFactory> factory) {
    url_loader_factory_ = std::move(factory);
  }

 private:
  raw_ptr<blink::WebNavigationControl> navigation_control_ = nullptr;
  bool did_finish_load_ = false;
  base::OnceClosure load_closure_;
  scoped_refptr<network::SharedURLLoaderFactory> url_loader_factory_;

  // The frame's navigation-associated interface provider (lazily created on the
  // first GetRemoteNavigationAssociatedInterfaces call) and the host's
  // BlobURLStore. The provider routes BlobURLStore requests synchronously,
  // in-stack, to blob_url_store_host_ so the renderer's [Sync] Register is
  // serviced during its own SyncWatch instead of deadlocking. See
  // navigation_associated_interfaces.h.
  std::unique_ptr<blink::AssociatedInterfaceProvider> nav_associated_provider_;
  std::unique_ptr<BlobURLStoreHost> blob_url_store_host_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_VIEW_LOCAL_FRAME_CLIENT_H_
