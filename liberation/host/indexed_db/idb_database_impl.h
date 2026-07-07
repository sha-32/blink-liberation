// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_INDEXED_DB_IDB_DATABASE_IMPL_H_
#define LIBERATION_HOST_INDEXED_DB_IDB_DATABASE_IMPL_H_

#include <cstdint>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "mojo/public/cpp/bindings/associated_receiver.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "mojo/public/cpp/bindings/pending_associated_receiver.h"
#include "mojo/public/cpp/bindings/pending_associated_remote.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_key.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_key_range.h"
#include "third_party/blink/public/mojom/indexeddb/indexeddb.mojom.h"

namespace liberation {

class IndexedDBContext;
class InMemoryBackingStore;

// One IndexedDB connection — implements `blink.mojom.IDBDatabase`. Mirrors
// the union of upstream `instance/Connection` + `instance/Database`, folded
// for single-process v1 (one in-process Blink, so connection and database
// collapse). Owns the out-of-band `IDBDatabaseCallbacks` channel and, while
// an open's upgrade is in flight, the open request's `IDBFactoryClient`
// (to send OpenSuccess after the versionchange transaction commits).
//
// Lifetime: process-lifetime, owned by IndexedDBContext (v1 never frees a
// connection — an in-memory host with one Blink; documented simplification).
// Its `backing_` points at the database's InMemoryBackingStore, which the
// context also never frees (DeleteDatabase resets it in place), so the
// pointer never dangles.
//
// 4.11c implements the open/versionchange path (RunUpgrade) and schema; the
// data reads (Get/Count/...) and CreateTransaction's data path are stubbed
// here and filled in 4.11d.
class IDBDatabaseImpl : public blink::mojom::IDBDatabase {
 public:
  IDBDatabaseImpl(IndexedDBContext* context, InMemoryBackingStore* backing);
  IDBDatabaseImpl(const IDBDatabaseImpl&) = delete;
  IDBDatabaseImpl& operator=(const IDBDatabaseImpl&) = delete;
  ~IDBDatabaseImpl() override;

  InMemoryBackingStore* backing() { return backing_; }

  // Bind our IDBDatabase receiver and return the remote to hand the
  // renderer (in UpgradeNeeded or OpenSuccess). Call once.
  mojo::PendingAssociatedRemote<blink::mojom::IDBDatabase> BindNewRemote();

  // Bind the per-connection out-of-band callbacks channel.
  void BindCallbacks(mojo::PendingAssociatedRemote<
                     blink::mojom::IDBDatabaseCallbacks> callbacks);

  // Drive a versionchange upgrade: bind the version-change transaction,
  // send UpgradeNeeded on `client`, and keep `client` so OpenSuccess can be
  // sent once that transaction commits. `old_version` is the pre-existing
  // version (NO_VERSION for a brand-new database).
  void RunUpgrade(
      mojo::AssociatedRemote<blink::mojom::IDBFactoryClient> client,
      mojo::PendingAssociatedReceiver<blink::mojom::IDBTransaction>
          version_change_transaction_receiver,
      int64_t transaction_id,
      int64_t old_version,
      int64_t new_version);

  // Called by an IDBTransactionImpl when it commits.
  void OnTransactionCommitted(int64_t transaction_id,
                              blink::mojom::IDBTransactionMode mode);

  // blink::mojom::IDBDatabase.
  void RenameObjectStore(int64_t transaction_id,
                         int64_t object_store_id,
                         const std::u16string& new_name) override;
  void CreateTransaction(
      mojo::PendingAssociatedReceiver<blink::mojom::IDBTransaction>
          transaction_receiver,
      int64_t transaction_id,
      const std::vector<int64_t>& object_store_ids,
      blink::mojom::IDBTransactionMode mode,
      blink::mojom::IDBTransactionDurability durability) override;
  void VersionChangeIgnored() override;
  void Get(int64_t transaction_id,
           int64_t object_store_id,
           int64_t index_id,
           blink::IndexedDBKeyRange key_range,
           bool key_only,
           GetCallback callback) override;
  void GetAll(int64_t transaction_id,
              int64_t object_store_id,
              int64_t index_id,
              blink::IndexedDBKeyRange key_range,
              blink::mojom::IDBGetAllResultType result_type,
              uint32_t max_count,
              blink::mojom::IDBCursorDirection direction,
              GetAllCallback callback) override;
  void OpenCursor(int64_t transaction_id,
                  int64_t object_store_id,
                  int64_t index_id,
                  blink::IndexedDBKeyRange key_range,
                  blink::mojom::IDBCursorDirection direction,
                  bool key_only,
                  blink::mojom::IDBTaskType task_type,
                  OpenCursorCallback callback) override;
  void Count(int64_t transaction_id,
             int64_t object_store_id,
             int64_t index_id,
             blink::IndexedDBKeyRange key_range,
             CountCallback callback) override;
  void DeleteRange(int64_t transaction_id,
                   int64_t object_store_id,
                   blink::IndexedDBKeyRange key_range,
                   DeleteRangeCallback callback) override;
  void GetKeyGeneratorCurrentNumber(
      int64_t transaction_id,
      int64_t object_store_id,
      GetKeyGeneratorCurrentNumberCallback callback) override;
  void Clear(int64_t transaction_id,
             int64_t object_store_id,
             ClearCallback callback) override;
  void CreateIndex(int64_t transaction_id,
                   int64_t object_store_id,
                   const blink::IndexedDBIndexMetadata& index) override;
  void DeleteIndex(int64_t transaction_id,
                   int64_t object_store_id,
                   int64_t index_id) override;
  void RenameIndex(int64_t transaction_id,
                   int64_t object_store_id,
                   int64_t index_id,
                   const std::u16string& new_name) override;
  void Abort(int64_t transaction_id) override;
  void DidBecomeInactive() override;
  void UpdatePriority(int32_t new_priority) override;

 private:
  raw_ptr<IndexedDBContext> context_;
  raw_ptr<InMemoryBackingStore> backing_;

  mojo::AssociatedReceiver<blink::mojom::IDBDatabase> receiver_{this};
  mojo::AssociatedRemote<blink::mojom::IDBDatabaseCallbacks> callbacks_;

  // Held only during an in-flight upgrade; reset after OpenSuccess.
  mojo::AssociatedRemote<blink::mojom::IDBFactoryClient> upgrade_client_;
  int64_t pending_new_version_ = 0;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_INDEXED_DB_IDB_DATABASE_IMPL_H_
