// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/view/navigation_associated_interfaces.h"

#include <utility>

#include "mojo/public/cpp/bindings/pending_associated_receiver.h"
#include "url/gurl.h"

namespace liberation {

BlobURLStoreHost::BlobURLStoreHost() = default;
BlobURLStoreHost::~BlobURLStoreHost() = default;

void BlobURLStoreHost::BindReceiver(
    mojo::ScopedInterfaceEndpointHandle handle) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  mojo::PendingAssociatedReceiver<blink::mojom::BlobURLStore> receiver(
      std::move(handle));
  // The renderer's endpoint pair is in pending association; give it a dedicated
  // pipe on this (main) thread so it has transport. The receiver has a [Sync]
  // method, so binding it here registers the endpoint for same-thread sync
  // servicing (AllowWokenUpBySyncWatchOnSameThread) — which is what lets the
  // renderer's [Sync] Register complete during its own SyncWatch.
  receiver.EnableUnassociatedUsage();
  receivers_.Add(this, std::move(receiver));
}

void BlobURLStoreHost::Register(mojo::PendingRemote<blink::mojom::Blob> blob,
                                const GURL& url,
                                RegisterCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  // Hold the blob alive under its public URL. Replying is what unblocks the
  // renderer's [Sync] createObjectURL.
  registrations_[url] = mojo::Remote<blink::mojom::Blob>(std::move(blob));
  std::move(callback).Run();
}

void BlobURLStoreHost::Revoke(const GURL& url) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  registrations_.erase(url);
}

void BlobURLStoreHost::ResolveAsURLLoaderFactory(
    const GURL& /*url*/,
    mojo::PendingReceiver<network::mojom::URLLoaderFactory> /*factory*/) {
  // v1: no blob-backed URLLoaderFactory. Dropping the receiver closes it; a
  // blob: subresource fetch fails cleanly rather than hanging. Deferred.
}

void BlobURLStoreHost::ResolveAsBlobURLToken(
    const GURL& /*url*/,
    mojo::PendingReceiver<blink::mojom::BlobURLToken> /*token*/,
    bool /*is_top_level_navigation*/) {
  // v1: blob URL navigation token resolution unsupported. Deferred.
}

}  // namespace liberation
