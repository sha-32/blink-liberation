// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/indexed_db/in_memory_backing_store.h"

#include <utility>

namespace liberation {

namespace {

// Whether `key` falls within `range` under IndexedDB key order. An invalid
// (None/Invalid) range bound means "unbounded" on that side.
bool KeyInRange(const blink::IndexedDBKey& key,
                const blink::IndexedDBKeyRange& range) {
  if (range.lower().IsValid()) {
    if (range.lower_open()) {
      // key must be strictly greater than lower: !(key <= lower).
      if (!range.lower().IsLessThan(key)) {
        return false;
      }
    } else if (key.IsLessThan(range.lower())) {
      return false;
    }
  }
  if (range.upper().IsValid()) {
    if (range.upper_open()) {
      // key must be strictly less than upper.
      if (!key.IsLessThan(range.upper())) {
        return false;
      }
    } else if (range.upper().IsLessThan(key)) {
      return false;
    }
  }
  return true;
}

}  // namespace

InMemoryBackingStore::ObjectStoreStorage::ObjectStoreStorage() = default;
InMemoryBackingStore::ObjectStoreStorage::ObjectStoreStorage(
    ObjectStoreStorage&&) = default;
InMemoryBackingStore::ObjectStoreStorage&
InMemoryBackingStore::ObjectStoreStorage::operator=(ObjectStoreStorage&&) =
    default;
InMemoryBackingStore::ObjectStoreStorage::~ObjectStoreStorage() = default;

InMemoryBackingStore::InMemoryBackingStore() = default;
InMemoryBackingStore::~InMemoryBackingStore() = default;

const InMemoryBackingStore::ObjectStoreStorage*
InMemoryBackingStore::FindStore(int64_t object_store_id) const {
  auto it = object_stores_.find(object_store_id);
  return it == object_stores_.end() ? nullptr : &it->second;
}

InMemoryBackingStore::ObjectStoreStorage* InMemoryBackingStore::FindStore(
    int64_t object_store_id) {
  auto it = object_stores_.find(object_store_id);
  return it == object_stores_.end() ? nullptr : &it->second;
}

bool InMemoryBackingStore::CreateObjectStore(
    int64_t object_store_id,
    std::u16string name,
    blink::IndexedDBKeyPath key_path,
    bool auto_increment) {
  if (object_stores_.contains(object_store_id)) {
    return false;
  }
  object_stores_[object_store_id];  // default-construct the storage.

  blink::IndexedDBObjectStoreMetadata store_metadata(
      std::move(name), object_store_id, std::move(key_path), auto_increment);
  metadata_.object_stores.insert_or_assign(object_store_id,
                                            std::move(store_metadata));
  if (object_store_id > metadata_.max_object_store_id) {
    metadata_.max_object_store_id = object_store_id;
  }
  return true;
}

bool InMemoryBackingStore::DeleteObjectStore(int64_t object_store_id) {
  if (!object_stores_.contains(object_store_id)) {
    return false;
  }
  object_stores_.erase(object_store_id);
  metadata_.object_stores.erase(object_store_id);
  return true;
}

bool InMemoryBackingStore::HasObjectStore(int64_t object_store_id) const {
  return FindStore(object_store_id) != nullptr;
}

void InMemoryBackingStore::ResetForDelete() {
  object_stores_.clear();
  metadata_.object_stores.clear();
  metadata_.version = blink::IndexedDBDatabaseMetadata::NO_VERSION;
  metadata_.max_object_store_id = 0;
}

bool InMemoryBackingStore::PutRecord(int64_t object_store_id,
                                     blink::IndexedDBKey key,
                                     std::string value_bits) {
  ObjectStoreStorage* store = FindStore(object_store_id);
  if (!store) {
    return false;
  }
  store->records.insert_or_assign(std::move(key), std::move(value_bits));
  return true;
}

std::optional<std::string> InMemoryBackingStore::GetValue(
    int64_t object_store_id,
    const blink::IndexedDBKeyRange& range) const {
  const ObjectStoreStorage* store = FindStore(object_store_id);
  if (!store) {
    return std::nullopt;
  }
  for (const auto& [key, value_bits] : store->records) {
    if (KeyInRange(key, range)) {
      return value_bits;
    }
  }
  return std::nullopt;
}

blink::IndexedDBKey InMemoryBackingStore::GetFirstKey(
    int64_t object_store_id,
    const blink::IndexedDBKeyRange& range) const {
  const ObjectStoreStorage* store = FindStore(object_store_id);
  if (store) {
    for (const auto& [key, value_bits] : store->records) {
      if (KeyInRange(key, range)) {
        return key.Clone();
      }
    }
  }
  return blink::IndexedDBKey(blink::mojom::IDBKeyType::Invalid);
}

uint32_t InMemoryBackingStore::Count(
    int64_t object_store_id,
    const blink::IndexedDBKeyRange& range) const {
  const ObjectStoreStorage* store = FindStore(object_store_id);
  if (!store) {
    return 0;
  }
  uint32_t count = 0;
  for (const auto& [key, value_bits] : store->records) {
    if (KeyInRange(key, range)) {
      ++count;
    }
  }
  return count;
}

bool InMemoryBackingStore::DeleteRange(
    int64_t object_store_id,
    const blink::IndexedDBKeyRange& range) {
  ObjectStoreStorage* store = FindStore(object_store_id);
  if (!store) {
    return false;
  }
  for (auto it = store->records.begin(); it != store->records.end();) {
    if (KeyInRange(it->first, range)) {
      it = store->records.erase(it);
    } else {
      ++it;
    }
  }
  return true;
}

bool InMemoryBackingStore::Clear(int64_t object_store_id) {
  ObjectStoreStorage* store = FindStore(object_store_id);
  if (!store) {
    return false;
  }
  store->records.clear();
  return true;
}

int64_t InMemoryBackingStore::GetKeyGeneratorCurrentNumber(
    int64_t object_store_id) const {
  const ObjectStoreStorage* store = FindStore(object_store_id);
  return store ? store->key_generator_current_number : 1;
}

int64_t InMemoryBackingStore::GetAndAdvanceKeyGenerator(
    int64_t object_store_id) {
  ObjectStoreStorage* store = FindStore(object_store_id);
  if (!store) {
    return 1;
  }
  return store->key_generator_current_number++;
}

void InMemoryBackingStore::MaybeUpdateKeyGenerator(int64_t object_store_id,
                                                   int64_t key) {
  ObjectStoreStorage* store = FindStore(object_store_id);
  if (store && key >= store->key_generator_current_number) {
    store->key_generator_current_number = key + 1;
  }
}

}  // namespace liberation
