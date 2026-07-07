// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// IndexedDB host driver for Phase 4.11. Drives blink.mojom.IDBFactory
// through the broker, exactly as the renderer would.
//
// 4.11a (skeleton): proves the broker -> IDBFactory dispatch chain is
// wired and that the skeleton *replies* rather than hanging:
//
//   1. RuntimeInit() — brings up the host (incl. the IDBFactory binder).
//   2. Bind an IDBFactory remote via the broker.
//   3. GetDatabaseInfo()        -> empty list (origin has no databases).
//   4. Open("db", 1)            -> the FactoryClient receives Error()
//                                  (open isn't implemented until 4.11c;
//                                  a clean error is the contract — a hang
//                                  would mean the open promise never
//                                  settles, the failure mode we must avoid).
//   5. Exit 0 iff both replies match expectation.
//
// 4.11c..e extend this binary into the real open -> versionchange ->
// put -> get round-trip capstone.

#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/run_loop.h"
#include "liberation/host/indexed_db/in_memory_backing_store.h"
#include "liberation/host/interface_broker.h"
#include "liberation/host/runtime_init.h"
#include "mojo/public/cpp/bindings/associated_receiver.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_associated_receiver.h"
#include "mojo/public/cpp/bindings/pending_associated_remote.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/base/big_buffer.h"
#include "mojo/public/cpp/bindings/pending_associated_receiver.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_key.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_key_path.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_key_range.h"
#include "third_party/blink/public/common/indexeddb/indexeddb_metadata.h"
#include "third_party/blink/public/mojom/indexeddb/indexeddb.mojom.h"

namespace {

// An exact-key (only-key) range over `key`, for point lookups/deletes.
blink::IndexedDBKeyRange OnlyKeyRange(const blink::IndexedDBKey& key) {
  return blink::IndexedDBKeyRange(key.Clone(), key.Clone(),
                                  /*lower_open=*/false, /*upper_open=*/false);
}

// An IDBValue wrapping opaque `bits` and no external objects.
blink::mojom::IDBValuePtr MakeValue(std::string_view bits) {
  return blink::mojom::IDBValue::New(
      mojo_base::BigBuffer(base::as_byte_span(bits)),
      std::vector<blink::mojom::IDBExternalObjectPtr>());
}

// The opaque bytes of an IDBValue, as a string.
std::string BitsOf(const blink::mojom::IDBValue& value) {
  return std::string(reinterpret_cast<const char*>(value.bits.data()),
                     value.bits.size());
}

// Synchronously fetch the origin's database list via IDBFactory.
std::vector<blink::mojom::IDBNameAndVersionPtr> GetDatabaseInfo(
    blink::mojom::IDBFactory* factory) {
  base::RunLoop loop;
  std::vector<blink::mojom::IDBNameAndVersionPtr> out;
  factory->GetDatabaseInfo(base::BindOnce(
      [](std::vector<blink::mojom::IDBNameAndVersionPtr>* out,
         base::OnceClosure quit,
         std::vector<blink::mojom::IDBNameAndVersionPtr> names_and_versions,
         blink::mojom::IDBErrorPtr error) {
        *out = std::move(names_and_versions);
        std::move(quit).Run();
      },
      &out, loop.QuitClosure()));
  loop.Run();
  return out;
}

// 4.11b: exercise the Mojo-free InMemoryBackingStore directly — create an
// object store, put/get/count/delete records keyed by IndexedDBKey order,
// and check the auto-increment key generator. Returns true iff every step
// matches expectation. Proves the backing store ahead of the 4.11c/d Mojo
// wiring.
bool CheckBackingStore() {
  liberation::InMemoryBackingStore store;

  constexpr int64_t kStoreId = 1;
  if (!store.CreateObjectStore(kStoreId, u"kv", blink::IndexedDBKeyPath(),
                               /*auto_increment=*/false)) {
    std::cerr << "backing: CreateObjectStore failed\n";
    return false;
  }
  if (!store.HasObjectStore(kStoreId) ||
      !store.metadata().object_stores.contains(kStoreId)) {
    std::cerr << "backing: object store not reflected in metadata\n";
    return false;
  }

  blink::IndexedDBKey alpha(std::u16string(u"alpha"));
  blink::IndexedDBKey beta(std::u16string(u"beta"));
  if (!store.PutRecord(kStoreId, alpha.Clone(), "value-alpha") ||
      !store.PutRecord(kStoreId, beta.Clone(), "value-beta")) {
    std::cerr << "backing: PutRecord failed\n";
    return false;
  }

  std::optional<std::string> got = store.GetValue(kStoreId, OnlyKeyRange(alpha));
  if (got != "value-alpha") {
    std::cerr << "backing: GetValue(alpha) mismatch\n";
    return false;
  }

  // Overwrite alpha; Get must return the new value.
  if (!store.PutRecord(kStoreId, alpha.Clone(), "value-alpha-2") ||
      store.GetValue(kStoreId, OnlyKeyRange(alpha)) != "value-alpha-2") {
    std::cerr << "backing: overwrite did not take effect\n";
    return false;
  }

  // Count over the full (unbounded) range.
  if (store.Count(kStoreId, blink::IndexedDBKeyRange()) != 2) {
    std::cerr << "backing: Count(all) != 2\n";
    return false;
  }

  // Delete alpha; one record left, alpha gone.
  if (!store.DeleteRange(kStoreId, OnlyKeyRange(alpha)) ||
      store.GetValue(kStoreId, OnlyKeyRange(alpha)).has_value() ||
      store.Count(kStoreId, blink::IndexedDBKeyRange()) != 1) {
    std::cerr << "backing: DeleteRange(alpha) wrong\n";
    return false;
  }

  // Key generator: fresh store hands out 1, 2, 3...; an explicit larger key
  // bumps it past.
  constexpr int64_t kAutoStoreId = 2;
  store.CreateObjectStore(kAutoStoreId, u"auto", blink::IndexedDBKeyPath(),
                          /*auto_increment=*/true);
  if (store.GetKeyGeneratorCurrentNumber(kAutoStoreId) != 1 ||
      store.GetAndAdvanceKeyGenerator(kAutoStoreId) != 1 ||
      store.GetAndAdvanceKeyGenerator(kAutoStoreId) != 2) {
    std::cerr << "backing: key generator sequence wrong\n";
    return false;
  }
  store.MaybeUpdateKeyGenerator(kAutoStoreId, 10);
  if (store.GetAndAdvanceKeyGenerator(kAutoStoreId) != 11) {
    std::cerr << "backing: key generator not bumped past explicit key\n";
    return false;
  }

  return true;
}

// The renderer side of an open/delete request. v1 4.11a only exercises the
// The renderer side of an open request. Captures which callbacks fired and
// the final metadata, and (when `create_object_store_id` is set) runs schema
// in the version-change transaction during UpgradeNeeded — exactly as a
// document's onupgradeneeded handler would.
class TestFactoryClient : public blink::mojom::IDBFactoryClient {
 public:
  TestFactoryClient() = default;
  TestFactoryClient(const TestFactoryClient&) = delete;
  TestFactoryClient& operator=(const TestFactoryClient&) = delete;

  // Inputs (set before Open()).
  base::OnceClosure on_settled;
  // The renderer-held version-change transaction remote; the client drives
  // schema on it inside UpgradeNeeded.
  raw_ptr<mojo::AssociatedRemote<blink::mojom::IDBTransaction>>
      version_change_txn = nullptr;
  // If >= 0, create this object store (named `object_store_name`) during the
  // upgrade, then commit.
  int64_t create_object_store_id = -1;
  std::u16string object_store_name;

  // Captured outputs.
  bool got_error = false;
  blink::mojom::IDBException error_code = blink::mojom::IDBException::kNoError;
  bool got_upgrade = false;
  int64_t upgrade_old_version = -99;
  bool got_open_success = false;
  bool open_success_passed_db = false;
  int64_t delete_old_version = -99;
  blink::IndexedDBDatabaseMetadata final_metadata;
  // The IDBDatabase connection (bound from UpgradeNeeded or OpenSuccess).
  mojo::AssociatedRemote<blink::mojom::IDBDatabase> database;

  // blink::mojom::IDBFactoryClient.
  void Error(blink::mojom::IDBException code,
             const std::u16string& message) override {
    got_error = true;
    error_code = code;
    Settle();
  }
  void Blocked(int64_t existing_version) override {}
  void UpgradeNeeded(
      mojo::PendingAssociatedRemote<blink::mojom::IDBDatabase> pending_database,
      int64_t old_version,
      blink::mojom::IDBDataLoss data_loss,
      const std::string& data_loss_message,
      const blink::IndexedDBDatabaseMetadata& db_metadata) override {
    got_upgrade = true;
    upgrade_old_version = old_version;
    database.Bind(std::move(pending_database));
    if (create_object_store_id >= 0) {
      (*version_change_txn)
          ->CreateObjectStore(create_object_store_id, object_store_name,
                              blink::IndexedDBKeyPath(),
                              /*auto_increment=*/false);
    }
    (*version_change_txn)->Commit(/*num_errors_handled=*/0);
    // OpenSuccess settles the request.
  }
  void OpenSuccess(
      mojo::PendingAssociatedRemote<blink::mojom::IDBDatabase> pending_database,
      const blink::IndexedDBDatabaseMetadata& metadata) override {
    got_open_success = true;
    open_success_passed_db = pending_database.is_valid();
    if (pending_database.is_valid()) {
      database.Bind(std::move(pending_database));
    }
    final_metadata = metadata;
    Settle();
  }
  void DeleteSuccess(int64_t old_version) override {
    delete_old_version = old_version;
    Settle();
  }

 private:
  void Settle() {
    if (on_settled) {
      std::move(on_settled).Run();
    }
  }
};

// The per-connection out-of-band channel. Unused by the 4.11a skeleton, but
// Open() requires a live receiver to bind.
class TestDatabaseCallbacks : public blink::mojom::IDBDatabaseCallbacks {
 public:
  void ForcedClose() override {}
  void VersionChange(int64_t old_version, int64_t new_version) override {}
  void Abort(int64_t transaction_id,
             blink::mojom::IDBException code,
             const std::u16string& message) override {}
  void Complete(int64_t transaction_id) override {}
};

}  // namespace

int main(int /*argc*/, char** /*argv*/) {
  // 4.11b: the backing store stands on its own (no engine needed).
  if (!CheckBackingStore()) {
    return 1;
  }

  liberation::RuntimeInit();

  liberation::InterfaceBroker* broker =
      liberation::GetInterfaceBrokerForTesting();
  if (!broker) {
    std::cerr << "no broker\n";
    return 1;
  }

  mojo::Remote<blink::mojom::IDBFactory> factory;
  broker->GetInterface(mojo::GenericPendingReceiver(
      blink::mojom::IDBFactory::Name_,
      factory.BindNewPipeAndPassReceiver().PassPipe()));

  // GetDatabaseInfo -> expect empty (no databases yet).
  if (!GetDatabaseInfo(factory.get()).empty()) {
    std::cerr << "GetDatabaseInfo: expected empty list before any open\n";
    return 1;
  }

  // Open("liberation-idb", 1) on a brand-new database -> expect UpgradeNeeded,
  // run a
  // createObjectStore in the version-change transaction, commit, and expect
  // OpenSuccess whose metadata reflects the new version + the created store.
  {
    base::RunLoop loop;
    TestFactoryClient client_impl;
    client_impl.on_settled = loop.QuitClosure();
    client_impl.create_object_store_id = 1;
    client_impl.object_store_name = u"kv";

    mojo::AssociatedReceiver<blink::mojom::IDBFactoryClient> client_receiver(
        &client_impl);

    TestDatabaseCallbacks db_callbacks_impl;
    mojo::AssociatedReceiver<blink::mojom::IDBDatabaseCallbacks>
        db_callbacks_receiver(&db_callbacks_impl);

    // The renderer holds the version-change transaction remote and drives
    // schema on it during UpgradeNeeded.
    mojo::AssociatedRemote<blink::mojom::IDBTransaction> version_change_txn;
    client_impl.version_change_txn = &version_change_txn;

    mojo::PendingAssociatedRemote<blink::mojom::IDBFactoryClient> client_pending;
    client_receiver.Bind(client_pending.InitWithNewEndpointAndPassReceiver());
    mojo::PendingAssociatedRemote<blink::mojom::IDBDatabaseCallbacks>
        db_callbacks_pending;
    db_callbacks_receiver.Bind(
        db_callbacks_pending.InitWithNewEndpointAndPassReceiver());

    factory->Open(std::move(client_pending), std::move(db_callbacks_pending),
                  u"liberation-idb", /*version=*/1,
                  version_change_txn.BindNewEndpointAndPassReceiver(),
                  /*transaction_id=*/1, /*priority=*/0);
    loop.Run();

    if (!client_impl.got_upgrade) {
      std::cerr << "Open: expected UpgradeNeeded for a new database\n";
      return 1;
    }
    if (client_impl.upgrade_old_version !=
        blink::IndexedDBDatabaseMetadata::NO_VERSION) {
      std::cerr << "Open: UpgradeNeeded old_version should be NO_VERSION, got "
                << client_impl.upgrade_old_version << "\n";
      return 1;
    }
    if (!client_impl.got_open_success) {
      std::cerr << "Open: expected OpenSuccess after the upgrade committed\n";
      return 1;
    }
    if (client_impl.open_success_passed_db) {
      std::cerr << "Open: OpenSuccess should carry a null database after an "
                   "upgrade (connection already delivered in UpgradeNeeded)\n";
      return 1;
    }
    if (client_impl.final_metadata.version != 1) {
      std::cerr << "Open: final metadata version should be 1, got "
                << client_impl.final_metadata.version << "\n";
      return 1;
    }
    auto& stores = client_impl.final_metadata.object_stores;
    auto store_it = stores.find(1);
    if (store_it == stores.end() || store_it->second.name != u"kv") {
      std::cerr << "Open: final metadata missing object store 1 named 'kv'\n";
      return 1;
    }

    // ---- 4.11d: put/get round-trip on the open connection --------------

    // Read-write transaction: put("greeting") = "hello-idb".
    mojo::AssociatedRemote<blink::mojom::IDBTransaction> rw_txn;
    client_impl.database->CreateTransaction(
        rw_txn.BindNewEndpointAndPassReceiver(), /*transaction_id=*/2,
        /*object_store_ids=*/{1}, blink::mojom::IDBTransactionMode::ReadWrite,
        blink::mojom::IDBTransactionDurability::Relaxed);
    {
      base::RunLoop put_loop;
      bool put_ok = false;
      rw_txn->Put(
          /*object_store_id=*/1, MakeValue("hello-idb"),
          blink::IndexedDBKey(std::u16string(u"greeting")),
          blink::mojom::IDBPutMode::AddOrUpdate,
          /*index_keys=*/{},
          base::BindOnce(
              [](bool* ok, base::OnceClosure quit,
                 blink::mojom::IDBTransactionPutResultPtr result) {
                *ok = result->is_key();
                std::move(quit).Run();
              },
              &put_ok, put_loop.QuitClosure()));
      put_loop.Run();
      if (!put_ok) {
        std::cerr << "Put: expected a key result\n";
        return 1;
      }
    }
    rw_txn->Commit(/*num_errors_handled=*/0);

    // Read-only transaction: get("greeting") -> "hello-idb".
    mojo::AssociatedRemote<blink::mojom::IDBTransaction> ro_txn;
    client_impl.database->CreateTransaction(
        ro_txn.BindNewEndpointAndPassReceiver(), /*transaction_id=*/3,
        /*object_store_ids=*/{1}, blink::mojom::IDBTransactionMode::ReadOnly,
        blink::mojom::IDBTransactionDurability::Relaxed);
    {
      base::RunLoop get_loop;
      std::string got;
      bool has_value = false;
      blink::IndexedDBKey greeting{std::u16string(u"greeting")};
      client_impl.database->Get(
          /*transaction_id=*/3, /*object_store_id=*/1,
          /*index_id=*/blink::IndexedDBIndexMetadata::kInvalidId,
          OnlyKeyRange(greeting), /*key_only=*/false,
          base::BindOnce(
              [](bool* has_value, std::string* got, base::OnceClosure quit,
                 blink::mojom::IDBDatabaseGetResultPtr result) {
                if (result->is_value() && result->get_value()->value) {
                  *has_value = true;
                  *got = BitsOf(*result->get_value()->value);
                }
                std::move(quit).Run();
              },
              &has_value, &got, get_loop.QuitClosure()));
      get_loop.Run();
      if (!has_value || got != "hello-idb") {
        std::cerr << "Get: expected value 'hello-idb', got "
                  << (has_value ? got : std::string("<empty>")) << "\n";
        return 1;
      }
    }
  }
  // The connection (and its transactions) are dropped here, as a document
  // closing the database would.

  // GetDatabaseInfo -> now lists the database at version 1.
  {
    auto info = GetDatabaseInfo(factory.get());
    if (info.size() != 1 || info[0]->name != u"liberation-idb" ||
        info[0]->version != 1) {
      std::cerr << "GetDatabaseInfo: expected one entry {liberation-idb, 1}, "
                   "got "
                << info.size() << " entries\n";
      return 1;
    }
  }

  // DeleteDatabase("liberation-idb") -> DeleteSuccess(old_version=1).
  {
    base::RunLoop loop;
    TestFactoryClient client_impl;
    client_impl.on_settled = loop.QuitClosure();
    mojo::AssociatedReceiver<blink::mojom::IDBFactoryClient> client_receiver(
        &client_impl);
    mojo::PendingAssociatedRemote<blink::mojom::IDBFactoryClient> client_pending;
    client_receiver.Bind(client_pending.InitWithNewEndpointAndPassReceiver());

    factory->DeleteDatabase(std::move(client_pending), u"liberation-idb",
                            /*force_close=*/false);
    loop.Run();

    if (client_impl.delete_old_version != 1) {
      std::cerr << "DeleteDatabase: expected DeleteSuccess(1), got "
                << client_impl.delete_old_version << "\n";
      return 1;
    }
  }

  // GetDatabaseInfo -> empty again after deletion.
  if (!GetDatabaseInfo(factory.get()).empty()) {
    std::cerr << "GetDatabaseInfo: expected empty list after DeleteDatabase\n";
    return 1;
  }

  std::cerr << "indexed_db 4.11 capstone ok (open/versionchange + put/get + "
               "getDatabaseInfo + deleteDatabase)\n";
  return 0;
}
