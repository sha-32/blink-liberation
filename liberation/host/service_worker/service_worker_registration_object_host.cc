// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/service_worker/service_worker_registration_object_host.h"

#include <utility>

#include "liberation/host/service_worker/service_worker_container_host.h"
#include "liberation/host/service_worker/service_worker_object_host.h"
#include "liberation/host/service_worker/service_worker_version.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_object.mojom.h"

namespace liberation {

ServiceWorkerRegistrationObjectHost::ServiceWorkerRegistrationObjectHost(
    ServiceWorkerContainerHostForClient* container_host,
    scoped_refptr<ServiceWorkerRegistration> registration)
    : container_host_(container_host),
      registration_(std::move(registration)) {
  registration_->AddListener(this);
}

ServiceWorkerRegistrationObjectHost::~ServiceWorkerRegistrationObjectHost() {
  registration_->RemoveListener(this);
}

blink::mojom::ServiceWorkerRegistrationObjectInfoPtr
ServiceWorkerRegistrationObjectHost::CreateObjectInfo() {
  auto info = blink::mojom::ServiceWorkerRegistrationObjectInfo::New();
  info->registration_id = registration_->id();
  info->scope = registration_->scope();
  info->update_via_cache = registration_->update_via_cache();
  receivers_.Add(this,
                 info->host_remote.InitWithNewEndpointAndPassReceiver());

  // Rebind the renderer-side remote. Upstream notes that a registration
  // object handle is tied to one renderer view of the registration; if
  // a second CreateObjectInfo() runs (e.g. a second container resolving
  // the same registration), the previous remote becomes unreachable.
  remote_registration_.reset();
  info->receiver = remote_registration_.BindNewEndpointAndPassReceiver();

  info->installing = CreateObjectInfoForVersion(
      registration_->installing_version());
  info->waiting = CreateObjectInfoForVersion(registration_->waiting_version());
  info->active = CreateObjectInfoForVersion(registration_->active_version());
  return info;
}

void ServiceWorkerRegistrationObjectHost::OnVersionAttributesChanged(
    ServiceWorkerRegistration* /*registration*/,
    blink::mojom::ChangedServiceWorkerObjectsMaskPtr changed_mask) {
  if (!remote_registration_) {
    return;
  }
  blink::mojom::ServiceWorkerObjectInfoPtr installing =
      changed_mask->installing
          ? CreateObjectInfoForVersion(registration_->installing_version())
          : nullptr;
  blink::mojom::ServiceWorkerObjectInfoPtr waiting =
      changed_mask->waiting
          ? CreateObjectInfoForVersion(registration_->waiting_version())
          : nullptr;
  blink::mojom::ServiceWorkerObjectInfoPtr active =
      changed_mask->active
          ? CreateObjectInfoForVersion(registration_->active_version())
          : nullptr;
  remote_registration_->SetServiceWorkerObjects(
      std::move(changed_mask), std::move(installing), std::move(waiting),
      std::move(active));
}

blink::mojom::ServiceWorkerObjectInfoPtr
ServiceWorkerRegistrationObjectHost::CreateObjectInfoForVersion(
    ServiceWorkerVersion* version) {
  if (!version || !container_host_) {
    return nullptr;
  }
  return container_host_->GetOrCreateVersionObjectHost(version)
      ->CreateCompleteObjectInfoToSend();
}

void ServiceWorkerRegistrationObjectHost::OnUpdateViaCacheChanged(
    ServiceWorkerRegistration* registration) {
  if (remote_registration_) {
    remote_registration_->SetUpdateViaCache(registration->update_via_cache());
  }
}

void ServiceWorkerRegistrationObjectHost::OnRegistrationFailed(
    ServiceWorkerRegistration* /*registration*/) {
  // Renderer-side wraps this as a register() / update() rejection.
  // The browser-side Job (4.10c) is responsible for triggering this
  // notification; 4.10b never reaches the failure path.
}

void ServiceWorkerRegistrationObjectHost::OnUpdateFound(
    ServiceWorkerRegistration* /*registration*/) {
  if (remote_registration_) {
    remote_registration_->UpdateFound();
  }
}

void ServiceWorkerRegistrationObjectHost::Update(
    blink::mojom::FetchClientSettingsObjectPtr
    /*outside_fetch_client_settings_object*/,
    UpdateCallback callback) {
  std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kAbort,
                          /*error_msg=*/std::string());
}

void ServiceWorkerRegistrationObjectHost::Unregister(
    UnregisterCallback callback) {
  std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kAbort,
                          /*error_msg=*/std::string());
}

void ServiceWorkerRegistrationObjectHost::EnableNavigationPreload(
    bool /*enable*/,
    EnableNavigationPreloadCallback callback) {
  std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kAbort,
                          /*error_msg=*/std::string());
}

void ServiceWorkerRegistrationObjectHost::GetNavigationPreloadState(
    GetNavigationPreloadStateCallback callback) {
  std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kAbort,
                          /*error_msg=*/std::string(),
                          /*state=*/nullptr);
}

void ServiceWorkerRegistrationObjectHost::SetNavigationPreloadHeader(
    const std::string& /*value*/,
    SetNavigationPreloadHeaderCallback callback) {
  std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kAbort,
                          /*error_msg=*/std::string());
}

}  // namespace liberation
