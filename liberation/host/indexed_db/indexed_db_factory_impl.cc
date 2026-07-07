// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/indexed_db/indexed_db_factory_impl.h"

#include <utility>

#include "liberation/host/indexed_db/idb_database_impl.h"
#include "liberation/host/indexed_db/indexed_db_context.h"
#include "liberation/host/indexed_db/in_memory_backing_store.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_metadata.h"

namespace liberation {

IDBFactoryImpl::IDBFactoryImpl(IndexedDBContext* context) : context_(context) {}

IDBFactoryImpl::~IDBFactoryImpl() = default;

void IDBFactoryImpl::Bind(
    mojo::PendingReceiver<blink::mojom::IDBFactory> receiver) {
  receivers_.Add(this, std::move(receiver));
}

void IDBFactoryImpl::GetDatabaseInfo(GetDatabaseInfoCallback callback) {
  std::move(callback).Run(
      context_->GetDatabaseInfo(),
      blink::mojom::IDBError::New(blink::mojom::IDBException::kNoError,
                                  std::u16string()));
}

void IDBFactoryImpl::Open(
    mojo::PendingAssociatedRemote<blink::mojom::IDBFactoryClient> client,
    mojo::PendingAssociatedRemote<blink::mojom::IDBDatabaseCallbacks>
        database_callbacks,
    const std::u16string& name,
    int64_t version,
    mojo::PendingAssociatedReceiver<blink::mojom::IDBTransaction>
        version_change_transaction_receiver,
    int64_t transaction_id,
    int32_t priority) {
  // `client` arrives associated with the IDBFactory pipe (it rode in as a
  // top-level arg of this call), so it is safe to bind and call back on
  // immediately.
  mojo::AssociatedRemote<blink::mojom::IDBFactoryClient> client_remote(
      std::move(client));

  InMemoryBackingStore* backing = context_->GetOrCreateDatabase(name);
  const int64_t old_version = backing->metadata().version;
  const bool has_explicit_version = version > 0;

  bool needs_upgrade = false;
  int64_t target_version = old_version;
  if (old_version == blink::IndexedDBDatabaseMetadata::NO_VERSION) {
    // Brand-new database: open at the requested version (or 1 if none).
    target_version = has_explicit_version ? version : 1;
    needs_upgrade = true;
  } else if (has_explicit_version && version > old_version) {
    target_version = version;
    needs_upgrade = true;
  } else if (has_explicit_version && version < old_version) {
    // Opening at a lower version than exists is a VersionError.
    client_remote->Error(
        blink::mojom::IDBException::kVersionError,
        u"The requested version is less than the existing version.");
    return;
  }

  IDBDatabaseImpl* connection = context_->CreateConnection(backing);
  connection->BindCallbacks(std::move(database_callbacks));

  if (needs_upgrade) {
    // The renderer runs schema changes in the version-change transaction and
    // commits it; OpenSuccess follows from OnTransactionCommitted.
    connection->RunUpgrade(std::move(client_remote),
                           std::move(version_change_transaction_receiver),
                           transaction_id, old_version, target_version);
  } else {
    // No upgrade: hand back the connection immediately. The renderer doesn't
    // create a version-change transaction, so its receiver is dropped.
    client_remote->OpenSuccess(connection->BindNewRemote(),
                               backing->metadata());
  }
}

void IDBFactoryImpl::DeleteDatabase(
    mojo::PendingAssociatedRemote<blink::mojom::IDBFactoryClient> client,
    const std::u16string& name,
    bool force_close) {
  // v1: no multi-connection close protocol. DeleteDatabase resets the named
  // database in place (see IndexedDBContext::DeleteDatabase) and reports the
  // prior version. force_close is moot — there is one in-process client.
  const int64_t old_version = context_->DeleteDatabase(name);
  mojo::AssociatedRemote<blink::mojom::IDBFactoryClient> client_remote(
      std::move(client));
  client_remote->DeleteSuccess(old_version);
}

}  // namespace liberation
