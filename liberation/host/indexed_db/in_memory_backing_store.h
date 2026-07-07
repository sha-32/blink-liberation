// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_INDEXED_DB_IN_MEMORY_BACKING_STORE_H_
#define LIBERATION_HOST_INDEXED_DB_IN_MEMORY_BACKING_STORE_H_

#include <cstdint>
#include <map>
#include <optional>
#include <string>

#include "third_party/blink/public/common/indexeddb/indexeddb_key.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_key_path.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_key_range.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_metadata.h"

namespace liberation {

// In-memory backing for a single IndexedDB database (process lifetime).
// Replaces upstream's LevelDB/SQLite IndexedDBBackingStore + the
// indexed_db_leveldb_coding byte layer entirely: records are kept in an
// ordered std::map keyed directly by blink::IndexedDBKey, using the kept
// IndexedDBKey::IsLessThan ordering, so there is no key encoding/decoding
// at all. This is the single biggest reason the v1 host is ~3-5K LOC and
// not ~8-9K. v2's persistent backing store would re-implement this narrow
// surface.
//
// Mojo-free by design — pure storage, unit-/smoke-checkable on its own.
// The mojom plumbing (IDBDatabaseImpl / IDBTransactionImpl) drives this in
// 4.11c/4.11d.
//
// Scope (v1): object stores keyed by primary key; auto-increment key
// generators. NOT here: indexes (index_id is ignored — only the object
// store, index_id==0, is served), blobs/external objects, persistence.
//
// IndexedDBKey is move-only (copy is deleted); callers move keys in and
// look up by const ref.
class InMemoryBackingStore {
 public:
  InMemoryBackingStore();
  InMemoryBackingStore(const InMemoryBackingStore&) = delete;
  InMemoryBackingStore& operator=(const InMemoryBackingStore&) = delete;
  ~InMemoryBackingStore();

  // The durable metadata copy (name/version/object stores). Read and
  // mutated by the connection during a versionchange transaction; the
  // committed state lives here for the database's lifetime.
  blink::IndexedDBDatabaseMetadata& metadata() { return metadata_; }
  const blink::IndexedDBDatabaseMetadata& metadata() const { return metadata_; }

  // ---- Schema (versionchange transactions only) -------------------------

  // Create an object store with the renderer-assigned `object_store_id`.
  // Updates both the per-store record map and `metadata().object_stores`.
  // No-op (returns false) if the id already exists.
  bool CreateObjectStore(int64_t object_store_id,
                         std::u16string name,
                         blink::IndexedDBKeyPath key_path,
                         bool auto_increment);

  // Remove an object store and all its records. Returns false if absent.
  bool DeleteObjectStore(int64_t object_store_id);

  bool HasObjectStore(int64_t object_store_id) const;

  // Reset to the "database does not exist" state in place: drop every object
  // store and record, and set the version back to NO_VERSION. Keeps the
  // object (and its name) alive so a live connection's pointer stays valid —
  // this is how the context implements DeleteDatabase without freeing the
  // store.
  void ResetForDelete();

  // ---- Data ops ---------------------------------------------------------

  // Insert or replace the record at `key`. Returns false if the object
  // store doesn't exist.
  bool PutRecord(int64_t object_store_id,
                 blink::IndexedDBKey key,
                 std::string value_bits);

  // Value bits for the first record whose key falls in `range`
  // (IndexedDB key order). std::nullopt if the store is missing or no
  // record matches.
  std::optional<std::string> GetValue(
      int64_t object_store_id,
      const blink::IndexedDBKeyRange& range) const;

  // Primary key of the first record in `range`, or an invalid key if none.
  blink::IndexedDBKey GetFirstKey(
      int64_t object_store_id,
      const blink::IndexedDBKeyRange& range) const;

  // Number of records whose key falls in `range`.
  uint32_t Count(int64_t object_store_id,
                 const blink::IndexedDBKeyRange& range) const;

  // Delete every record whose key falls in `range`. Returns false if the
  // store is missing.
  bool DeleteRange(int64_t object_store_id,
                   const blink::IndexedDBKeyRange& range);

  // Remove all records from the store (keeps the store). Returns false if
  // absent.
  bool Clear(int64_t object_store_id);

  // ---- Key generator (auto-increment) -----------------------------------

  // Next number the generator would hand out (1-based; 1 on a fresh store).
  int64_t GetKeyGeneratorCurrentNumber(int64_t object_store_id) const;

  // Return the current generator number and advance by one. Used for an
  // auto-increment Put with no explicit key.
  int64_t GetAndAdvanceKeyGenerator(int64_t object_store_id);

  // If `key` is a number >= the current generator value, bump the generator
  // past it (so a later auto key won't collide with an explicit one).
  void MaybeUpdateKeyGenerator(int64_t object_store_id, int64_t key);

 private:
  // Records ordered by IndexedDB key order.
  struct IndexedDBKeyLess {
    bool operator()(const blink::IndexedDBKey& a,
                    const blink::IndexedDBKey& b) const {
      return a.IsLessThan(b);
    }
  };
  using RecordMap =
      std::map<blink::IndexedDBKey, std::string, IndexedDBKeyLess>;

  struct ObjectStoreStorage {
    ObjectStoreStorage();
    ObjectStoreStorage(ObjectStoreStorage&&);
    ObjectStoreStorage& operator=(ObjectStoreStorage&&);
    ~ObjectStoreStorage();

    RecordMap records;
    // Next auto-increment value to assign (1-based).
    int64_t key_generator_current_number = 1;
  };

  const ObjectStoreStorage* FindStore(int64_t object_store_id) const;
  ObjectStoreStorage* FindStore(int64_t object_store_id);

  blink::IndexedDBDatabaseMetadata metadata_;
  std::map<int64_t, ObjectStoreStorage> object_stores_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_INDEXED_DB_IN_MEMORY_BACKING_STORE_H_
