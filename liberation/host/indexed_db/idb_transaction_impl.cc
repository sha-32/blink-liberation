// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/indexed_db/idb_transaction_impl.h"

#include <string>
#include <utility>

#include "liberation/host/indexed_db/idb_database_impl.h"
#include "liberation/host/indexed_db/in_memory_backing_store.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_key_range.h"

namespace liberation {

IDBTransactionImpl::IDBTransactionImpl(IDBDatabaseImpl* database,
                                       int64_t transaction_id,
                                       blink::mojom::IDBTransactionMode mode)
    : database_(database), transaction_id_(transaction_id), mode_(mode) {}

IDBTransactionImpl::~IDBTransactionImpl() = default;

void IDBTransactionImpl::CreateObjectStore(
    int64_t object_store_id,
    const std::u16string& name,
    const blink::IndexedDBKeyPath& key_path,
    bool auto_increment) {
  database_->backing()->CreateObjectStore(object_store_id, name, key_path,
                                          auto_increment);
}

void IDBTransactionImpl::DeleteObjectStore(int64_t object_store_id) {
  database_->backing()->DeleteObjectStore(object_store_id);
}

void IDBTransactionImpl::Put(int64_t object_store_id,
                             blink::mojom::IDBValuePtr value,
                             blink::IndexedDBKey key,
                             blink::mojom::IDBPutMode mode,
                             std::vector<blink::IndexedDBIndexKeys> index_keys,
                             PutCallback callback) {
  auto reply_error = [&callback](blink::mojom::IDBException code,
                                 std::u16string message) {
    std::move(callback).Run(
        blink::mojom::IDBTransactionPutResult::NewErrorResult(
            blink::mojom::IDBError::New(code, std::move(message))));
  };

  // v1: no blob system, so a value carrying external objects can't be stored.
  if (!value->external_objects.empty()) {
    reply_error(blink::mojom::IDBException::kDataError,
                u"indexed_db host: values with blobs/files are not supported "
                u"(v1)");
    return;
  }

  InMemoryBackingStore* backing = database_->backing();
  if (!backing->HasObjectStore(object_store_id)) {
    reply_error(blink::mojom::IDBException::kUnknownError,
                u"indexed_db host: unknown object store");
    return;
  }

  // Resolve the record's primary key: use the explicit key if present,
  // otherwise generate one (auto-increment). An explicit numeric key bumps
  // the generator past it.
  blink::IndexedDBKey record_key;
  if (key.IsValid()) {
    if (key.type() == blink::mojom::IDBKeyType::Number) {
      backing->MaybeUpdateKeyGenerator(object_store_id,
                                       static_cast<int64_t>(key.number()));
    }
    record_key = std::move(key);
  } else {
    const int64_t generated =
        backing->GetAndAdvanceKeyGenerator(object_store_id);
    record_key = blink::IndexedDBKey(static_cast<double>(generated),
                                     blink::mojom::IDBKeyType::Number);
  }

  // `add()` (AddOnly) must fail if a record already exists at the key.
  if (mode == blink::mojom::IDBPutMode::AddOnly) {
    blink::IndexedDBKeyRange only_key(record_key.Clone(), record_key.Clone(),
                                      /*lower_open=*/false,
                                      /*upper_open=*/false);
    if (backing->GetValue(object_store_id, only_key).has_value()) {
      reply_error(blink::mojom::IDBException::kConstraintError,
                  u"Key already exists in the object store.");
      return;
    }
  }

  std::string bits(reinterpret_cast<const char*>(value->bits.data()),
                   value->bits.size());

  blink::IndexedDBKey reply_key = record_key.Clone();
  backing->PutRecord(object_store_id, std::move(record_key), std::move(bits));
  std::move(callback).Run(
      blink::mojom::IDBTransactionPutResult::NewKey(std::move(reply_key)));
}

void IDBTransactionImpl::SetIndexKeys(int64_t object_store_id,
                                      blink::IndexedDBKey primary_key,
                                      blink::IndexedDBIndexKeys index_keys) {
  // v1: indexes are out of scope. No-op.
}

void IDBTransactionImpl::SetIndexKeysDone() {
  // v1: indexes are out of scope. No-op.
}

void IDBTransactionImpl::Commit(int64_t num_errors_handled) {
  database_->OnTransactionCommitted(transaction_id_, mode_);
}

}  // namespace liberation
