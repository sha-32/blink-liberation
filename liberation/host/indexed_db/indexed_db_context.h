// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_INDEXED_DB_INDEXED_DB_CONTEXT_H_
#define LIBERATION_HOST_INDEXED_DB_INDEXED_DB_CONTEXT_H_

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "liberation/host/indexed_db/indexed_db_factory_impl.h"
#include "liberation/host/indexed_db/in_memory_backing_store.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "third_party/blink/public/mojom/indexeddb/indexeddb.mojom.h"

namespace liberation {

class IDBDatabaseImpl;

// Process-lifetime owner of the host's IndexedDB state. Mirrors upstream
// `IndexedDBContextImpl`: the single object the rest of the host holds,
// owning the `IDBFactory` implementation and (4.11b+) the in-memory
// database map keyed by name. v1 is in-memory for the process lifetime;
// persistence is v2.
//
// RuntimeInit constructs one and registers a broker binder for
// `blink.mojom.IDBFactory` that forwards to BindFactory().
class IndexedDBContext {
 public:
  IndexedDBContext();
  IndexedDBContext(const IndexedDBContext&) = delete;
  IndexedDBContext& operator=(const IndexedDBContext&) = delete;
  ~IndexedDBContext();

  // Bind an incoming `IDBFactory` pipe (from the broker binder) into the
  // factory's receiver set.
  void BindFactory(mojo::PendingReceiver<blink::mojom::IDBFactory> receiver);

  // Return the backing store for `name`, creating an empty one (version
  // NO_VERSION, no object stores) on first use. The store lives for the
  // process lifetime and is never freed — DeleteDatabase resets it in place
  // (see DeleteDatabase) so live connections' pointers never dangle.
  InMemoryBackingStore* GetOrCreateDatabase(const std::u16string& name);

  // The backing store for `name`, or nullptr if it was never opened.
  InMemoryBackingStore* FindDatabase(const std::u16string& name);

  // Reset the named database to the "doesn't exist" state in place and
  // return its prior version (0 if it didn't exist or had no version, as
  // the spec requires for oldVersion).
  int64_t DeleteDatabase(const std::u16string& name);

  // Names + versions of databases that currently exist (have a committed
  // version). Feeds IDBFactory.GetDatabaseInfo.
  std::vector<blink::mojom::IDBNameAndVersionPtr> GetDatabaseInfo() const;

  // Create a new connection bound to `backing`. Owned by the context for
  // the process lifetime (v1 never closes a connection).
  IDBDatabaseImpl* CreateConnection(InMemoryBackingStore* backing);

 private:
  // The `window.indexedDB` implementation. Constructed with `this` so it
  // can reach the database map.
  std::unique_ptr<IDBFactoryImpl> factory_;

  // name -> backing store. Never erased (DeleteDatabase resets in place).
  std::map<std::u16string, std::unique_ptr<InMemoryBackingStore>> databases_;

  // Live connections. v1 keeps them for the process lifetime.
  std::vector<std::unique_ptr<IDBDatabaseImpl>> connections_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_INDEXED_DB_INDEXED_DB_CONTEXT_H_
