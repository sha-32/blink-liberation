// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/storage_host.h"

#include <utility>

#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/common/tokens/tokens.h"

namespace liberation {

namespace {

// Hard ceiling for a single StorageArea: the mojom-declared quota plus
// the over-quota allowance. Bytes counted are key + value across all
// entries (not pair overhead). v1 enforces the limit server-side and
// reports Put failure via the callback; clients also gate at their
// end before the IPC, per storage_area.mojom.
constexpr size_t kStorageAreaLimit =
    blink::mojom::StorageArea::kPerStorageAreaQuota +
    blink::mojom::StorageArea::kPerStorageAreaOverQuotaAllowance;

}  // namespace

// ------ StorageAreaImpl -------------------------------------------------

StorageAreaImpl::StorageAreaImpl() = default;
StorageAreaImpl::~StorageAreaImpl() = default;

void StorageAreaImpl::BindReceiver(
    mojo::PendingReceiver<blink::mojom::StorageArea> receiver) {
  receivers_.Add(this, std::move(receiver));
}

void StorageAreaImpl::AddObserver(
    mojo::PendingRemote<blink::mojom::StorageAreaObserver> observer) {
  observers_.Add(std::move(observer));
}

void StorageAreaImpl::CopyDataInto(StorageAreaImpl* target) const {
  target->data_ = data_;
  target->total_size_ = total_size_;
}

void StorageAreaImpl::Put(
    const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& value,
    const std::optional<std::vector<uint8_t>>& /*client_old_value*/,
    blink::mojom::StorageAreaSourcePtr source,
    PutCallback callback) {
  // Compute the new total size after the candidate write. If the key
  // exists, its old value's bytes are about to disappear; if not, the
  // key itself adds to the total.
  auto it = data_.find(key);
  size_t delta = value.size();
  if (it != data_.end()) {
    delta -= it->second.size();
  } else {
    delta += key.size();
  }
  if (total_size_ + delta > kStorageAreaLimit) {
    // Quota exceeded. Tell the source so it can roll back its cache;
    // tell every observer so caches stay consistent.
    for (auto& observer : observers_) {
      observer->KeyChangeFailed(
          key, source ? source.Clone() : blink::mojom::StorageAreaSourcePtr());
    }
    std::move(callback).Run(/*success=*/false);
    return;
  }

  std::optional<std::vector<uint8_t>> old_value;
  if (it != data_.end()) {
    old_value = it->second;
    it->second = value;
  } else {
    data_.emplace(key, value);
  }
  total_size_ += delta;

  for (auto& observer : observers_) {
    observer->KeyChanged(
        key, value, old_value,
        source ? source.Clone() : blink::mojom::StorageAreaSourcePtr());
  }
  std::move(callback).Run(/*success=*/true);
}

void StorageAreaImpl::Delete(
    const std::vector<uint8_t>& key,
    const std::optional<std::vector<uint8_t>>& /*client_old_value*/,
    blink::mojom::StorageAreaSourcePtr source,
    DeleteCallback callback) {
  std::optional<std::vector<uint8_t>> old_value;
  auto it = data_.find(key);
  if (it != data_.end()) {
    old_value = std::move(it->second);
    total_size_ -= key.size() + old_value->size();
    data_.erase(it);
  }
  for (auto& observer : observers_) {
    observer->KeyDeleted(
        key, old_value,
        source ? source.Clone() : blink::mojom::StorageAreaSourcePtr());
  }
  std::move(callback).Run();
}

void StorageAreaImpl::DeleteAll(
    blink::mojom::StorageAreaSourcePtr source,
    mojo::PendingRemote<blink::mojom::StorageAreaObserver> new_observer,
    DeleteAllCallback callback) {
  bool was_nonempty = !data_.empty();
  data_.clear();
  total_size_ = 0;

  // Per storage_area.mojom: a new_observer attached to DeleteAll must
  // see the corresponding AllDeleted as its first observed event, so
  // add it before broadcasting.
  if (new_observer) {
    observers_.Add(std::move(new_observer));
  }
  for (auto& observer : observers_) {
    observer->AllDeleted(
        was_nonempty,
        source ? source.Clone() : blink::mojom::StorageAreaSourcePtr());
  }
  std::move(callback).Run();
}

void StorageAreaImpl::GetAll(
    mojo::PendingRemote<blink::mojom::StorageAreaObserver> new_observer,
    GetAllCallback callback) {
  if (new_observer) {
    observers_.Add(std::move(new_observer));
  }
  std::vector<blink::mojom::KeyValuePtr> snapshot;
  snapshot.reserve(data_.size());
  for (const auto& [key, value] : data_) {
    snapshot.push_back(blink::mojom::KeyValue::New(key, value));
  }
  std::move(callback).Run(std::move(snapshot));
}

// ------ DomStorageHost --------------------------------------------------

DomStorageHost::DomStorageHost() = default;
DomStorageHost::~DomStorageHost() = default;

void DomStorageHost::BindProvider(
    mojo::PendingReceiver<blink::mojom::DomStorageProvider> receiver) {
  provider_receivers_.Add(this, std::move(receiver));
}

void DomStorageHost::BindDomStorage(
    mojo::PendingReceiver<blink::mojom::DomStorage> receiver,
    mojo::PendingRemote<blink::mojom::DomStorageClient> client) {
  dom_storage_receivers_.Add(this, std::move(receiver));
  clients_.Add(std::move(client));
}

void DomStorageHost::OpenLocalStorage(
    const blink::StorageKey& storage_key,
    const blink::LocalFrameToken& /*local_frame_token*/,
    mojo::PendingReceiver<blink::mojom::StorageArea> receiver) {
  auto& area = local_storage_areas_[storage_key];
  if (!area) {
    area = std::make_unique<StorageAreaImpl>();
  }
  area->BindReceiver(std::move(receiver));
}

void DomStorageHost::BindSessionStorageNamespace(
    const std::string& namespace_id,
    mojo::PendingReceiver<blink::mojom::SessionStorageNamespace> receiver) {
  // Ensure the namespace exists so a subsequent Clone has somewhere
  // to read from even if no area has been bound yet.
  session_storage_namespaces_[namespace_id];
  session_namespace_receivers_.Add(this, std::move(receiver), namespace_id);
}

void DomStorageHost::BindSessionStorageArea(
    const blink::StorageKey& storage_key,
    const blink::LocalFrameToken& /*local_frame_token*/,
    const std::string& namespace_id,
    mojo::PendingReceiver<blink::mojom::StorageArea> receiver) {
  auto& areas = session_storage_namespaces_[namespace_id];
  auto& area = areas[storage_key];
  if (!area) {
    area = std::make_unique<StorageAreaImpl>();
  }
  area->BindReceiver(std::move(receiver));
}

void DomStorageHost::Clone(const std::string& clone_to_namespace_id) {
  // The current dispatch's context tells us which namespace the
  // caller's SessionStorageNamespace remote belongs to.
  const std::string& source_id = session_namespace_receivers_.current_context();

  // Forking a namespace into itself would just be a no-op; guard so
  // we don't end up clearing then re-copying the same areas.
  if (source_id == clone_to_namespace_id) {
    return;
  }

  const auto source_it = session_storage_namespaces_.find(source_id);
  auto& target = session_storage_namespaces_[clone_to_namespace_id];
  if (source_it == session_storage_namespaces_.end()) {
    // Source has no areas; target is left empty but registered (so a
    // later BindSessionStorageArea call lands in the right map).
    return;
  }

  for (const auto& [storage_key, source_area] : source_it->second) {
    auto& target_area = target[storage_key];
    if (!target_area) {
      target_area = std::make_unique<StorageAreaImpl>();
    }
    source_area->CopyDataInto(target_area.get());
  }
}

}  // namespace liberation
