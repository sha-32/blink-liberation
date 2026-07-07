// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_INDEXED_DB_INDEXED_DB_FACTORY_IMPL_H_
#define LIBERATION_HOST_INDEXED_DB_INDEXED_DB_FACTORY_IMPL_H_

#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "mojo/public/cpp/bindings/pending_associated_receiver.h"
#include "mojo/public/cpp/bindings/pending_associated_remote.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "third_party/blink/public/mojom/indexeddb/indexeddb.mojom.h"

namespace liberation {

class IndexedDBContext;

// The browser side of `window.indexedDB` — implements
// `blink.mojom.IDBFactory`. Mirrors upstream `IndexedDBFactory` /
// `IndexedDBFactoryImpl`, but for single-process, in-memory liberation.
// One instance lives for the host's lifetime, owned by IndexedDBContext;
// every broker bind adds another receiver to `receivers_` (v1 has one
// in-process Blink, but the receiver-set shape keeps the contract uniform
// with upstream multi-frame code).
//
// 4.11a: skeleton. `Open` reports a clean `Error` (so a renderer open
// request rejects rather than hangs); `GetDatabaseInfo` returns empty;
// `DeleteDatabase` acks. 4.11c replaces `Open` with the real
// open / versionchange choreography and 4.11d the data path.
//
// Dual-interface note (PLAN.md "Versions"): this is the Mojo path,
// deleted in liberation-N. A direct raw-virtual IDB surface is TODO when
// the direct-call API stabilizes.
class IDBFactoryImpl : public blink::mojom::IDBFactory {
 public:
  explicit IDBFactoryImpl(IndexedDBContext* context);
  IDBFactoryImpl(const IDBFactoryImpl&) = delete;
  IDBFactoryImpl& operator=(const IDBFactoryImpl&) = delete;
  ~IDBFactoryImpl() override;

  // Add another `IDBFactory` pipe (from the broker binder).
  void Bind(mojo::PendingReceiver<blink::mojom::IDBFactory> receiver);

  // blink::mojom::IDBFactory.
  void GetDatabaseInfo(GetDatabaseInfoCallback callback) override;
  void Open(mojo::PendingAssociatedRemote<blink::mojom::IDBFactoryClient> client,
            mojo::PendingAssociatedRemote<blink::mojom::IDBDatabaseCallbacks>
                database_callbacks,
            const std::u16string& name,
            int64_t version,
            mojo::PendingAssociatedReceiver<blink::mojom::IDBTransaction>
                version_change_transaction_receiver,
            int64_t transaction_id,
            int32_t priority) override;
  void DeleteDatabase(
      mojo::PendingAssociatedRemote<blink::mojom::IDBFactoryClient> client,
      const std::u16string& name,
      bool force_close) override;

 private:
  // The process-lifetime owner; holds the database map (4.11b+). Outlives
  // this factory.
  raw_ptr<IndexedDBContext> context_;

  mojo::ReceiverSet<blink::mojom::IDBFactory> receivers_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_INDEXED_DB_INDEXED_DB_FACTORY_IMPL_H_
