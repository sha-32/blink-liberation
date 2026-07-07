// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/indexed_db/idb_database_impl.h"

#include <utility>

#include "base/containers/span.h"
#include "liberation/host/indexed_db/idb_transaction_impl.h"
#include "liberation/host/indexed_db/in_memory_backing_store.h"
#include "mojo/public/cpp/base/big_buffer.h"
#include "mojo/public/cpp/bindings/self_owned_associated_receiver.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_key_path.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_metadata.h"

namespace liberation {

namespace {

// An object-store read addresses the store itself (not an index) iff
// `index_id` is the invalid sentinel. v1 serves only object-store reads;
// real index ids reply empty (indexes are v2).
bool IsObjectStoreRead(int64_t index_id) {
  return index_id == blink::IndexedDBIndexMetadata::kInvalidId;
}

}  // namespace

IDBDatabaseImpl::IDBDatabaseImpl(IndexedDBContext* context,
                                 InMemoryBackingStore* backing)
    : context_(context), backing_(backing) {}

IDBDatabaseImpl::~IDBDatabaseImpl() = default;

mojo::PendingAssociatedRemote<blink::mojom::IDBDatabase>
IDBDatabaseImpl::BindNewRemote() {
  mojo::PendingAssociatedRemote<blink::mojom::IDBDatabase> remote;
  receiver_.Bind(remote.InitWithNewEndpointAndPassReceiver());
  return remote;
}

void IDBDatabaseImpl::BindCallbacks(
    mojo::PendingAssociatedRemote<blink::mojom::IDBDatabaseCallbacks>
        callbacks) {
  callbacks_.Bind(std::move(callbacks));
}

void IDBDatabaseImpl::RunUpgrade(
    mojo::AssociatedRemote<blink::mojom::IDBFactoryClient> client,
    mojo::PendingAssociatedReceiver<blink::mojom::IDBTransaction>
        version_change_transaction_receiver,
    int64_t transaction_id,
    int64_t old_version,
    int64_t new_version) {
  upgrade_client_ = std::move(client);
  pending_new_version_ = new_version;

  // Bind the version-change transaction before announcing UpgradeNeeded, so
  // the renderer's CreateObjectStore calls (which it issues from its
  // onupgradeneeded handler) arrive at a live receiver.
  mojo::MakeSelfOwnedAssociatedReceiver(
      std::make_unique<IDBTransactionImpl>(
          this, transaction_id,
          blink::mojom::IDBTransactionMode::VersionChange),
      std::move(version_change_transaction_receiver));

  // The metadata the renderer should see during the upgrade reflects the
  // new version; existing object stores (none, for a brand-new database)
  // come along. The backing store's own version is only advanced on commit.
  blink::IndexedDBDatabaseMetadata metadata = backing_->metadata();
  metadata.version = new_version;

  upgrade_client_->UpgradeNeeded(BindNewRemote(), old_version,
                                 blink::mojom::IDBDataLoss::None, std::string(),
                                 metadata);
}

void IDBDatabaseImpl::OnTransactionCommitted(
    int64_t transaction_id,
    blink::mojom::IDBTransactionMode mode) {
  if (callbacks_) {
    callbacks_->Complete(transaction_id);
  }
  if (mode == blink::mojom::IDBTransactionMode::VersionChange) {
    // The upgrade transaction committed: the new version is now durable, and
    // the open request succeeds. OpenSuccess carries a null database remote
    // because the connection was already delivered in UpgradeNeeded.
    backing_->metadata().version = pending_new_version_;
    if (upgrade_client_) {
      upgrade_client_->OpenSuccess(
          mojo::PendingAssociatedRemote<blink::mojom::IDBDatabase>(),
          backing_->metadata());
      upgrade_client_.reset();
    }
  }
}

void IDBDatabaseImpl::RenameObjectStore(int64_t transaction_id,
                                        int64_t object_store_id,
                                        const std::u16string& new_name) {
  auto it = backing_->metadata().object_stores.find(object_store_id);
  if (it != backing_->metadata().object_stores.end()) {
    it->second.name = new_name;
  }
}

void IDBDatabaseImpl::CreateTransaction(
    mojo::PendingAssociatedReceiver<blink::mojom::IDBTransaction>
        transaction_receiver,
    int64_t transaction_id,
    const std::vector<int64_t>& object_store_ids,
    blink::mojom::IDBTransactionMode mode,
    blink::mojom::IDBTransactionDurability durability) {
  // The transaction operates against this connection's backing store; the
  // scope (object_store_ids) and durability aren't enforced in v1.
  mojo::MakeSelfOwnedAssociatedReceiver(
      std::make_unique<IDBTransactionImpl>(this, transaction_id, mode),
      std::move(transaction_receiver));
}

void IDBDatabaseImpl::VersionChangeIgnored() {}

void IDBDatabaseImpl::Get(int64_t transaction_id,
                          int64_t object_store_id,
                          int64_t index_id,
                          blink::IndexedDBKeyRange key_range,
                          bool key_only,
                          GetCallback callback) {
  if (!IsObjectStoreRead(index_id)) {
    // Index-keyed lookups are v2.
    std::move(callback).Run(blink::mojom::IDBDatabaseGetResult::NewEmpty(true));
    return;
  }

  if (key_only) {
    blink::IndexedDBKey key =
        backing_->GetFirstKey(object_store_id, key_range);
    if (!key.IsValid()) {
      std::move(callback).Run(
          blink::mojom::IDBDatabaseGetResult::NewEmpty(true));
      return;
    }
    std::move(callback).Run(
        blink::mojom::IDBDatabaseGetResult::NewKey(std::move(key)));
    return;
  }

  std::optional<std::string> bits =
      backing_->GetValue(object_store_id, key_range);
  if (!bits) {
    std::move(callback).Run(blink::mojom::IDBDatabaseGetResult::NewEmpty(true));
    return;
  }
  auto value = blink::mojom::IDBValue::New(
      mojo_base::BigBuffer(base::as_byte_span(*bits)),
      std::vector<blink::mojom::IDBExternalObjectPtr>());
  auto return_value = blink::mojom::IDBReturnValue::New(
      std::move(value), blink::IndexedDBKey(), blink::IndexedDBKeyPath());
  std::move(callback).Run(
      blink::mojom::IDBDatabaseGetResult::NewValue(std::move(return_value)));
}

void IDBDatabaseImpl::GetAll(int64_t transaction_id,
                             int64_t object_store_id,
                             int64_t index_id,
                             blink::IndexedDBKeyRange key_range,
                             blink::mojom::IDBGetAllResultType result_type,
                             uint32_t max_count,
                             blink::mojom::IDBCursorDirection direction,
                             GetAllCallback callback) {
  // v1: GetAll streaming is out of scope. Reply with no records, no sink.
  std::move(callback).Run(
      std::vector<blink::mojom::IDBRecordPtr>(),
      mojo::PendingAssociatedReceiver<
          blink::mojom::IDBDatabaseGetAllResultSink>());
}

void IDBDatabaseImpl::OpenCursor(int64_t transaction_id,
                                 int64_t object_store_id,
                                 int64_t index_id,
                                 blink::IndexedDBKeyRange key_range,
                                 blink::mojom::IDBCursorDirection direction,
                                 bool key_only,
                                 blink::mojom::IDBTaskType task_type,
                                 OpenCursorCallback callback) {
  // v1: cursors are out of scope. Reply "empty" (end of source).
  std::move(callback).Run(
      blink::mojom::IDBDatabaseOpenCursorResult::NewEmpty(true));
}

void IDBDatabaseImpl::Count(int64_t transaction_id,
                            int64_t object_store_id,
                            int64_t index_id,
                            blink::IndexedDBKeyRange key_range,
                            CountCallback callback) {
  const uint32_t count =
      IsObjectStoreRead(index_id)
          ? backing_->Count(object_store_id, key_range)
          : 0;
  std::move(callback).Run(/*success=*/true, count);
}

void IDBDatabaseImpl::DeleteRange(int64_t transaction_id,
                                  int64_t object_store_id,
                                  blink::IndexedDBKeyRange key_range,
                                  DeleteRangeCallback callback) {
  backing_->DeleteRange(object_store_id, key_range);
  std::move(callback).Run(/*success=*/true);
}

void IDBDatabaseImpl::GetKeyGeneratorCurrentNumber(
    int64_t transaction_id,
    int64_t object_store_id,
    GetKeyGeneratorCurrentNumberCallback callback) {
  std::move(callback).Run(
      backing_->GetKeyGeneratorCurrentNumber(object_store_id),
      /*error=*/nullptr);
}

void IDBDatabaseImpl::Clear(int64_t transaction_id,
                            int64_t object_store_id,
                            ClearCallback callback) {
  backing_->Clear(object_store_id);
  std::move(callback).Run(/*success=*/true);
}

void IDBDatabaseImpl::CreateIndex(int64_t transaction_id,
                                  int64_t object_store_id,
                                  const blink::IndexedDBIndexMetadata& index) {
  // v1: indexes are out of scope. No-op.
}

void IDBDatabaseImpl::DeleteIndex(int64_t transaction_id,
                                  int64_t object_store_id,
                                  int64_t index_id) {}

void IDBDatabaseImpl::RenameIndex(int64_t transaction_id,
                                  int64_t object_store_id,
                                  int64_t index_id,
                                  const std::u16string& new_name) {}

void IDBDatabaseImpl::Abort(int64_t transaction_id) {
  // v1: no abort/rollback (writes are eager). No-op.
}

void IDBDatabaseImpl::DidBecomeInactive() {}

void IDBDatabaseImpl::UpdatePriority(int32_t new_priority) {}

}  // namespace liberation
