// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_INDEXED_DB_IDB_TRANSACTION_IMPL_H_
#define LIBERATION_HOST_INDEXED_DB_IDB_TRANSACTION_IMPL_H_

#include <cstdint>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_key.h"
#include "third_party/blink/public/mojom/indexeddb/indexeddb.mojom.h"

namespace liberation {

class IDBDatabaseImpl;

// One IndexedDB transaction — implements `blink.mojom.IDBTransaction`.
// Mirrors upstream `instance/Transaction`, trimmed for single-process,
// in-memory v1: schema ops (CreateObjectStore/DeleteObjectStore) and Put
// apply eagerly to the connection's backing store; Commit just fires the
// connection's completion path.
//
// Lifetime: self-owned (bound via mojo::MakeSelfOwnedAssociatedReceiver),
// so it lives until the renderer drops the transaction's associated pipe.
// It holds a raw_ptr back to its owning IDBDatabaseImpl, which is a
// process-lifetime connection (see IndexedDBContext), so the back-pointer
// never dangles.
//
// v1 simplifications: no abort/rollback (schema and data writes are eager;
// Abort is a no-op); index_keys are ignored (indexes are v2);
// SetIndexKeys/SetIndexKeysDone are no-ops.
class IDBTransactionImpl : public blink::mojom::IDBTransaction {
 public:
  IDBTransactionImpl(IDBDatabaseImpl* database,
                     int64_t transaction_id,
                     blink::mojom::IDBTransactionMode mode);
  IDBTransactionImpl(const IDBTransactionImpl&) = delete;
  IDBTransactionImpl& operator=(const IDBTransactionImpl&) = delete;
  ~IDBTransactionImpl() override;

  // blink::mojom::IDBTransaction.
  void CreateObjectStore(int64_t object_store_id,
                         const std::u16string& name,
                         const blink::IndexedDBKeyPath& key_path,
                         bool auto_increment) override;
  void DeleteObjectStore(int64_t object_store_id) override;
  void Put(int64_t object_store_id,
           blink::mojom::IDBValuePtr value,
           blink::IndexedDBKey key,
           blink::mojom::IDBPutMode mode,
           std::vector<blink::IndexedDBIndexKeys> index_keys,
           PutCallback callback) override;
  void SetIndexKeys(int64_t object_store_id,
                    blink::IndexedDBKey primary_key,
                    blink::IndexedDBIndexKeys index_keys) override;
  void SetIndexKeysDone() override;
  void Commit(int64_t num_errors_handled) override;

 private:
  raw_ptr<IDBDatabaseImpl> database_;
  const int64_t transaction_id_;
  const blink::mojom::IDBTransactionMode mode_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_INDEXED_DB_IDB_TRANSACTION_IMPL_H_
