// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_VIEW_NAVIGATION_ASSOCIATED_INTERFACES_H_
#define LIBERATION_HOST_VIEW_NAVIGATION_ASSOCIATED_INTERFACES_H_

#include <map>

#include "base/sequence_checker.h"
#include "mojo/public/cpp/bindings/associated_receiver_set.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/bindings/scoped_interface_endpoint_handle.h"
#include "third_party/blink/public/mojom/blob/blob.mojom.h"
#include "third_party/blink/public/mojom/blob/blob_url_store.mojom.h"

class GURL;

namespace liberation {

// Host end of a frame's BlobURLStore — backs URL.createObjectURL /
// revokeObjectURL. v1 keeps an in-memory url -> blob mapping: it holds the
// registered blob's remote alive (so a future resolve could serve it) and
// replies to the [Sync] Register so the renderer's createObjectURL returns. The
// Resolve* paths are unimplemented in v1 (no blob-backed URLLoaderFactory yet —
// a blob: subresource won't load), so a page that *uses* the resulting blob URL
// for a subresource sees that one resource fail, but it does not hang. The point
// of v1 is to break the Register deadlock; blob serving is a follow-up.
//
// THREADING / WHY THE SYNCHRONOUS BIND. A frame obtains BlobURLStore as a
// navigation-associated interface and calls its [Sync] Register from the main
// (Blink) thread, in the same call stack as createObjectURL. The renderer sends
// the interface-bind request (GetAssociatedInterface) and the sync Register
// back to back, then blocks the main thread in SyncWatch. Mojo does not
// dispatch the async bind during a same-thread sync wait, so any lazily-bound
// receiver is never bound and the reply never comes — the corpus "theguardian
// deadlock". The fix: BindReceiver() is invoked SYNCHRONOUSLY, in-stack, from
// blink::AssociatedInterfaceProvider::GetInterface (via the liberation binder
// seam) BEFORE the renderer issues Register. EnableUnassociatedUsage() gives the
// endpoint pair a dedicated pipe on this (main) thread; the receiver — which has
// a [Sync] method — self-registers for AllowWokenUpBySyncWatchOnSameThread, so
// the renderer's own SyncWatch services the Register inline and replies. No
// extra thread, no cross-thread router teardown.
class BlobURLStoreHost : public blink::mojom::BlobURLStore {
 public:
  BlobURLStoreHost();
  ~BlobURLStoreHost() override;

  BlobURLStoreHost(const BlobURLStoreHost&) = delete;
  BlobURLStoreHost& operator=(const BlobURLStoreHost&) = delete;

  // Synchronously binds a renderer-provided endpoint handle to this store. Must
  // run on the main thread, in-stack from GetInterface, before the renderer's
  // [Sync] Register (see the class comment).
  void BindReceiver(mojo::ScopedInterfaceEndpointHandle handle);

  // blink::mojom::BlobURLStore:
  void Register(mojo::PendingRemote<blink::mojom::Blob> blob,
                const GURL& url,
                RegisterCallback callback) override;
  void Revoke(const GURL& url) override;
  void ResolveAsURLLoaderFactory(
      const GURL& url,
      mojo::PendingReceiver<network::mojom::URLLoaderFactory> factory) override;
  void ResolveAsBlobURLToken(
      const GURL& url,
      mojo::PendingReceiver<blink::mojom::BlobURLToken> token,
      bool is_top_level_navigation) override;

 private:
  // url -> blob remote. Keeps the blob alive for the lifetime of the
  // registration (mirrors upstream BlobURLStoreImpl's ownership semantics).
  std::map<GURL, mojo::Remote<blink::mojom::Blob>> registrations_;
  mojo::AssociatedReceiverSet<blink::mojom::BlobURLStore> receivers_;
  SEQUENCE_CHECKER(sequence_checker_);
};

}  // namespace liberation

#endif  // LIBERATION_HOST_VIEW_NAVIGATION_ASSOCIATED_INTERFACES_H_
