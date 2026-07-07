// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/view/local_frame_client.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/task/single_thread_task_runner.h"
#include "mojo/public/cpp/bindings/scoped_interface_endpoint_handle.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_provider.h"
#include "third_party/blink/public/mojom/blob/blob_url_store.mojom.h"
#include "third_party/blink/public/web/web_navigation_control.h"

namespace liberation {

LocalFrameClient::LocalFrameClient() = default;
LocalFrameClient::~LocalFrameClient() = default;

void LocalFrameClient::BindToFrame(blink::WebNavigationControl* frame) {
  navigation_control_ = frame;
}

void LocalFrameClient::DidFinishLoad() {
  did_finish_load_ = true;
  if (load_closure_) {
    std::move(load_closure_).Run();
  }
}

void LocalFrameClient::DidStopLoading() {}

scoped_refptr<network::SharedURLLoaderFactory>
LocalFrameClient::GetURLLoaderFactory() {
  // Blink calls this for subresource loads (LocalFrameClientImpl::
  // GetURLLoaderFactory). Returns the host-backed factory set via
  // set_url_loader_factory (Phase 4.13b); null until set (4.13a static loads
  // had no subresources).
  return url_loader_factory_;
}

blink::AssociatedInterfaceProvider*
LocalFrameClient::GetRemoteNavigationAssociatedInterfaces() {
  if (!nav_associated_provider_) {
    // A local (no-remote) provider: nav-associated interfaces the host doesn't
    // implement (LocalFrameHost, etc., requested at frame init) are accepted
    // and dropped, as with the default empty provider. The one interface we do
    // serve, BlobURLStore, is registered through the liberation binder seam so
    // GetInterface binds it SYNCHRONOUSLY, in the renderer's call stack, before
    // the [Sync] Register — see navigation_associated_interfaces.h for why that
    // (rather than the async GetAssociatedInterface bind) is what avoids the
    // deadlock.
    blob_url_store_host_ = std::make_unique<BlobURLStoreHost>();
    nav_associated_provider_ =
        std::make_unique<blink::AssociatedInterfaceProvider>(
            base::SingleThreadTaskRunner::GetCurrentDefault());
    nav_associated_provider_->SetBinderForLiberation(
        blink::mojom::BlobURLStore::Name_,
        base::BindRepeating(&BlobURLStoreHost::BindReceiver,
                            base::Unretained(blob_url_store_host_.get())));
  }
  return nav_associated_provider_.get();
}

}  // namespace liberation
