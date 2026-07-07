// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/indexed_db/indexed_db_context.h"

#include <utility>

#include "liberation/host/indexed_db/idb_database_impl.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_metadata.h"

namespace liberation {

IndexedDBContext::IndexedDBContext()
    : factory_(std::make_unique<IDBFactoryImpl>(this)) {}

IndexedDBContext::~IndexedDBContext() = default;

void IndexedDBContext::BindFactory(
    mojo::PendingReceiver<blink::mojom::IDBFactory> receiver) {
  factory_->Bind(std::move(receiver));
}

InMemoryBackingStore* IndexedDBContext::GetOrCreateDatabase(
    const std::u16string& name) {
  auto it = databases_.find(name);
  if (it == databases_.end()) {
    auto backing = std::make_unique<InMemoryBackingStore>();
    backing->metadata().name = name;
    it = databases_.emplace(name, std::move(backing)).first;
  }
  return it->second.get();
}

InMemoryBackingStore* IndexedDBContext::FindDatabase(
    const std::u16string& name) {
  auto it = databases_.find(name);
  return it == databases_.end() ? nullptr : it->second.get();
}

int64_t IndexedDBContext::DeleteDatabase(const std::u16string& name) {
  InMemoryBackingStore* backing = FindDatabase(name);
  if (!backing) {
    return 0;
  }
  int64_t old_version = backing->metadata().version;
  if (old_version == blink::IndexedDBDatabaseMetadata::NO_VERSION) {
    old_version = 0;
  }
  backing->ResetForDelete();
  return old_version;
}

std::vector<blink::mojom::IDBNameAndVersionPtr>
IndexedDBContext::GetDatabaseInfo() const {
  std::vector<blink::mojom::IDBNameAndVersionPtr> result;
  for (const auto& [name, backing] : databases_) {
    const int64_t version = backing->metadata().version;
    if (version != blink::IndexedDBDatabaseMetadata::NO_VERSION) {
      result.push_back(blink::mojom::IDBNameAndVersion::New(name, version));
    }
  }
  return result;
}

IDBDatabaseImpl* IndexedDBContext::CreateConnection(
    InMemoryBackingStore* backing) {
  connections_.push_back(std::make_unique<IDBDatabaseImpl>(this, backing));
  return connections_.back().get();
}

}  // namespace liberation
