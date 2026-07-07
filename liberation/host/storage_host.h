// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_STORAGE_HOST_H_
#define LIBERATION_HOST_STORAGE_HOST_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "mojo/public/cpp/bindings/remote_set.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
// LocalFrameToken is a `using` alias for base::TokenType<...>, not a
// class, so it can't be forward-declared. Pull tokens.h in directly.
#include "third_party/blink/public/common/tokens/tokens.h"
#include "third_party/blink/public/mojom/dom_storage/dom_storage.mojom.h"
#include "third_party/blink/public/mojom/dom_storage/session_storage_namespace.mojom.h"
#include "third_party/blink/public/mojom/dom_storage/storage_area.mojom.h"

namespace liberation {

// liberation/host's storage subsystem — the browser-side of DOM Storage
// (localStorage, sessionStorage). Cookies live in a separate CookieHost
// (Phase 4.9d). Phase 4.9a wires the broker dispatch chain only:
// DomStorageProvider -> DomStorage. The Open*/Bind* methods drop their
// receivers (caller observes disconnect = "unavailable"); 4.9b/4.9c
// fill in the real backing.
//
// Single-process: one DomStorageHost lives for the life of the runtime;
// each Blink-side StorageController acquires one DomStorageProvider via
// the broker and one DomStorage via BindDomStorage(). v1 never has
// more than one Blink in-process, but the receiver-set shape keeps the
// host's contract uniform with upstream multi-renderer code.
//
// Dual-interface pattern (PLAN.md "Versions"):
// - Mojo path: DomStorageHost. Used by Blink today. Deleted in
//   liberation-N.
// - Direct path: StorageHost. liberation-N keeps; populates as the
//   real direct-call API stabilizes. Empty for now.

// ------ Direct path (kept by vN) ----------------------------------------

class StorageHost {
 public:
  StorageHost(const StorageHost&) = delete;
  StorageHost& operator=(const StorageHost&) = delete;
  virtual ~StorageHost() = default;

 protected:
  StorageHost() = default;
};

// ------ Mojo path (deleted by vN) ---------------------------------------

// One key-value store. v1 is in-memory; persistence is post-v1.
// Multiple bindings per area (the same Blink storage area can be
// fanned out across frames). Observers see Put/Delete/DeleteAll
// notifications; AddObserver remotes are kept in a RemoteSet that
// auto-prunes on disconnect.
class StorageAreaImpl : public blink::mojom::StorageArea {
 public:
  StorageAreaImpl();
  StorageAreaImpl(const StorageAreaImpl&) = delete;
  StorageAreaImpl& operator=(const StorageAreaImpl&) = delete;
  ~StorageAreaImpl() override;

  void BindReceiver(
      mojo::PendingReceiver<blink::mojom::StorageArea> receiver);

  // Deep-copy this area's stored entries into `target`. Used by
  // SessionStorageNamespace::Clone to fork a namespace's areas.
  // Does not touch `target`'s receivers/observers.
  void CopyDataInto(StorageAreaImpl* target) const;

  // blink::mojom::StorageArea.
  void AddObserver(
      mojo::PendingRemote<blink::mojom::StorageAreaObserver> observer) override;
  void Put(const std::vector<uint8_t>& key,
           const std::vector<uint8_t>& value,
           const std::optional<std::vector<uint8_t>>& client_old_value,
           blink::mojom::StorageAreaSourcePtr source,
           PutCallback callback) override;
  void Delete(const std::vector<uint8_t>& key,
              const std::optional<std::vector<uint8_t>>& client_old_value,
              blink::mojom::StorageAreaSourcePtr source,
              DeleteCallback callback) override;
  void DeleteAll(
      blink::mojom::StorageAreaSourcePtr source,
      mojo::PendingRemote<blink::mojom::StorageAreaObserver> new_observer,
      DeleteAllCallback callback) override;
  void GetAll(mojo::PendingRemote<blink::mojom::StorageAreaObserver>
                  new_observer,
              GetAllCallback callback) override;

 private:
  // Sum of key.size() + value.size() across data_. Tracked to enforce
  // the 10 MiB per-area quota declared in storage_area.mojom.
  size_t total_size_ = 0;

  std::map<std::vector<uint8_t>, std::vector<uint8_t>> data_;

  mojo::ReceiverSet<blink::mojom::StorageArea> receivers_;
  mojo::RemoteSet<blink::mojom::StorageAreaObserver> observers_;
};

class DomStorageHost : public blink::mojom::DomStorageProvider,
                       public blink::mojom::DomStorage,
                       public blink::mojom::SessionStorageNamespace {
 public:
  DomStorageHost();
  DomStorageHost(const DomStorageHost&) = delete;
  DomStorageHost& operator=(const DomStorageHost&) = delete;
  ~DomStorageHost() override;

  // Bind a new DomStorageProvider pipe. Called from the InterfaceBroker
  // binder registration.
  void BindProvider(
      mojo::PendingReceiver<blink::mojom::DomStorageProvider> receiver);

  // blink::mojom::DomStorageProvider.
  void BindDomStorage(
      mojo::PendingReceiver<blink::mojom::DomStorage> receiver,
      mojo::PendingRemote<blink::mojom::DomStorageClient> client) override;

  // blink::mojom::DomStorage. Stubs in 4.9a — receivers dropped on
  // return. Local-storage backing lands in 4.9b, session-storage in
  // 4.9c.
  void OpenLocalStorage(
      const blink::StorageKey& storage_key,
      const blink::LocalFrameToken& local_frame_token,
      mojo::PendingReceiver<blink::mojom::StorageArea> receiver) override;
  void BindSessionStorageNamespace(
      const std::string& namespace_id,
      mojo::PendingReceiver<blink::mojom::SessionStorageNamespace> receiver)
      override;
  void BindSessionStorageArea(
      const blink::StorageKey& storage_key,
      const blink::LocalFrameToken& local_frame_token,
      const std::string& namespace_id,
      mojo::PendingReceiver<blink::mojom::StorageArea> receiver) override;

  // blink::mojom::SessionStorageNamespace.
  void Clone(const std::string& clone_to_namespace_id) override;

 private:
  // Per-namespace storage-key -> area map. v1 keeps these in memory
  // for the host's lifetime; sessionStorage in upstream is also
  // process-lifetime by design.
  using NamespaceAreas =
      std::map<blink::StorageKey, std::unique_ptr<StorageAreaImpl>>;

  // Local-storage areas, keyed by origin. Created lazily on first
  // OpenLocalStorage call; lifetime = host lifetime (v1 has no
  // eviction).
  NamespaceAreas local_storage_areas_;

  // Session-storage namespaces, keyed by namespace_id.
  std::map<std::string, NamespaceAreas> session_storage_namespaces_;

  mojo::ReceiverSet<blink::mojom::DomStorageProvider> provider_receivers_;
  mojo::ReceiverSet<blink::mojom::DomStorage> dom_storage_receivers_;
  // SessionStorageNamespace receivers carry their namespace_id as
  // per-receiver context, so Clone() can identify its source.
  mojo::ReceiverSet<blink::mojom::SessionStorageNamespace, std::string>
      session_namespace_receivers_;
  mojo::RemoteSet<blink::mojom::DomStorageClient> clients_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_STORAGE_HOST_H_
