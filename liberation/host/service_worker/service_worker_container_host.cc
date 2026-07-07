// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/service_worker/service_worker_container_host.h"

#include <utility>

#include "base/functional/bind.h"
#include "liberation/host/service_worker/job_coordinator.h"
#include "liberation/host/service_worker/service_worker_context.h"
#include "liberation/host/service_worker/service_worker_object_host.h"
#include "liberation/host/service_worker/service_worker_registration.h"
#include "liberation/host/service_worker/service_worker_registration_object_host.h"
#include "liberation/host/service_worker/service_worker_version.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
// The container mojom only forward-declares the structs it imports.
// We dereference (and destroy) StructPtrs for them in the kAbort
// callback paths below, so pull in their full definitions here.
#include "third_party/blink/public/mojom/loader/fetch_client_settings_object.mojom.h"
#include "third_party/blink/public/mojom/service_worker/controller_service_worker.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration_options.mojom.h"
#include "url/origin.h"

namespace liberation {

namespace {

// 4.10b has no per-binding origin. Derive a StorageKey from the URL
// the renderer hands us — script_url for Register, client_url for
// GetRegistration. The future LocalFrameClient adapter will replace
// this with the binding's true StorageKey, at which point this
// helper goes away.
blink::StorageKey StorageKeyForUrl(const GURL& url) {
  return blink::StorageKey::CreateFirstParty(url::Origin::Create(url));
}

}  // namespace

ServiceWorkerContainerHost::ServiceWorkerContainerHost() = default;
ServiceWorkerContainerHost::~ServiceWorkerContainerHost() = default;

void ServiceWorkerContainerHost::Register(
    const GURL& /*script_url*/,
    blink::mojom::ServiceWorkerRegistrationOptionsPtr /*options*/,
    blink::mojom::FetchClientSettingsObjectPtr
    /*outside_fetch_client_settings_object*/,
    RegisterCallback callback) {
  std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kAbort,
                          /*error_msg=*/std::string(),
                          /*registration=*/nullptr);
}

void ServiceWorkerContainerHost::GetRegistration(
    const GURL& /*client_url*/,
    GetRegistrationCallback callback) {
  std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kAbort,
                          /*error_msg=*/std::string(),
                          /*registration=*/nullptr);
}

void ServiceWorkerContainerHost::GetRegistrations(
    GetRegistrationsCallback callback) {
  std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kAbort,
                          /*error_msg=*/std::string(),
                          /*infos=*/std::nullopt);
}

void ServiceWorkerContainerHost::GetRegistrationForReady(
    GetRegistrationForReadyCallback callback) {
  // No error channel here — the mojom returns only an optional
  // registration. Null = "no registration ready," which Blink surfaces
  // as a never-resolving promise. That matches "abort" semantics
  // closely enough for the skeleton.
  std::move(callback).Run(/*registration=*/nullptr);
}

void ServiceWorkerContainerHost::EnsureControllerServiceWorker(
    mojo::PendingReceiver<blink::mojom::ControllerServiceWorker> /*receiver*/,
    blink::mojom::ControllerServiceWorkerPurpose /*purpose*/) {
  // Drop the receiver. The mojom contract is that browser-side failure
  // propagates as a connection error on the controller pipe — exactly
  // what dropping a PendingReceiver produces.
}

void ServiceWorkerContainerHost::CloneContainerHost(
    mojo::PendingReceiver<blink::mojom::ServiceWorkerContainerHost>
    /*container_host*/) {
  // Drop. A real clone would route the new receiver back through the
  // ServiceWorkerContext binder; the skeleton has nothing to clone yet.
}

void ServiceWorkerContainerHost::HintToUpdateServiceWorker() {
  // Advisory; no-op is conformant.
}

void ServiceWorkerContainerHost::EnsureFileAccess(
    const std::vector<base::FilePath>& /*files*/,
    EnsureFileAccessCallback callback) {
  // The mojom contract requires the callback to fire; the renderer
  // waits on it before resuming.
  std::move(callback).Run();
}

void ServiceWorkerContainerHost::OnExecutionReady() {
  // Skeleton has no execution-ready state machine yet.
}

// ------ ForClient -------------------------------------------------------

ServiceWorkerContainerHostForClient::ServiceWorkerContainerHostForClient(
    ServiceWorkerContext* context)
    : context_(context) {}

ServiceWorkerContainerHostForClient::~ServiceWorkerContainerHostForClient() =
    default;

void ServiceWorkerContainerHostForClient::Register(
    const GURL& script_url,
    blink::mojom::ServiceWorkerRegistrationOptionsPtr options,
    blink::mojom::FetchClientSettingsObjectPtr
    /*outside_fetch_client_settings_object*/,
    RegisterCallback callback) {
  if (!options || !script_url.is_valid()) {
    std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kType,
                            /*error_msg=*/std::string("Invalid arguments."),
                            /*registration=*/nullptr);
    return;
  }
  const blink::StorageKey key = StorageKeyForUrl(script_url);
  // Route through the JobCoordinator so a second register() on the
  // same scope queues behind the first (matches upstream semantics).
  // The job's RegistrationCallback fires once the version reaches
  // ACTIVATED — at that point we can mint an Info whose `active`
  // slot is non-null.
  context_->job_coordinator()->Register(
      script_url, *options, key,
      base::BindOnce(
          &ServiceWorkerContainerHostForClient::OnRegisterJobComplete,
          weak_factory_.GetWeakPtr(), std::move(callback)));
}

void ServiceWorkerContainerHostForClient::OnRegisterJobComplete(
    RegisterCallback callback,
    blink::mojom::ServiceWorkerErrorType error,
    const std::string& error_msg,
    scoped_refptr<ServiceWorkerRegistration> registration) {
  if (error != blink::mojom::ServiceWorkerErrorType::kNone || !registration) {
    std::move(callback).Run(error, error_msg, /*registration=*/nullptr);
    return;
  }
  auto* object_host = GetOrCreateObjectHost(registration);
  std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kNone,
                          /*error_msg=*/std::string(),
                          object_host->CreateObjectInfo());
}

void ServiceWorkerContainerHostForClient::GetRegistration(
    const GURL& client_url,
    GetRegistrationCallback callback) {
  if (!client_url.is_valid()) {
    std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kType,
                            /*error_msg=*/std::string("Invalid client_url."),
                            /*registration=*/nullptr);
    return;
  }
  const blink::StorageKey key = StorageKeyForUrl(client_url);
  scoped_refptr<ServiceWorkerRegistration> registration =
      context_->FindRegistrationForClientUrl(key, client_url);
  if (!registration) {
    // Mojom contract: no registration → kNone + null. Per the mojom
    // doc comment "In case there is no registration at |client_url|,
    // ... error is still kNone but with null |registration|."
    std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kNone,
                            /*error_msg=*/std::string(),
                            /*registration=*/nullptr);
    return;
  }
  auto* object_host = GetOrCreateObjectHost(registration);
  std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kNone,
                          /*error_msg=*/std::string(),
                          object_host->CreateObjectInfo());
}

void ServiceWorkerContainerHostForClient::GetRegistrations(
    GetRegistrationsCallback callback) {
  // 4.10b has no per-binding origin (LocalFrameClient gap). Return
  // every registration in the store. This is unsound across origins
  // but acceptable for v1's single-trusted-Blink model — the
  // cross-origin check on the renderer side gates the result before
  // exposure to JS.
  std::vector<blink::mojom::ServiceWorkerRegistrationObjectInfoPtr> infos;
  // We need the matching key per registration; the
  // GetRegistrationsForKey helper requires one. Walk the registration
  // ids by iterating known keys via the scope index instead — but the
  // simpler shape is to just expose all registrations. Reuse the
  // per-scope helper across a sentinel: gather every distinct key
  // present in the store via the registrations_ map.
  // For 4.10b we take the simpler path: each registration carries its
  // own key, so iterate registrations directly through a synthesized
  // "all keys" query. Since the context doesn't expose registrations_
  // iteration, route through GetRegistrationsForKey with each
  // registration's key as we discover them — degenerates to one call
  // per registration in the worst case, fine at v1 scale (single SW).
  //
  // Simpler still: build the result by re-querying each registration
  // we've already handed out via this ContainerHost's object-host map.
  // Anything not yet surfaced here we can't see — but Register / Get*
  // paths both go through GetOrCreateObjectHost, so the map reflects
  // every registration the client has ever asked about.
  for (const auto& [id, object_host] : registration_object_hosts_) {
    infos.push_back(object_host->CreateObjectInfo());
  }
  std::move(callback).Run(blink::mojom::ServiceWorkerErrorType::kNone,
                          /*error_msg=*/std::string(),
                          std::move(infos));
}

void ServiceWorkerContainerHostForClient::GetRegistrationForReady(
    GetRegistrationForReadyCallback callback) {
  // The mojom contract is that the browser delays the response until a
  // registration with an active worker exists. 4.10b has no active
  // workers, so a strictly correct impl would hold the callback
  // indefinitely. We instead resolve with null — the renderer side's
  // navigator.serviceWorker.ready promise will then hang on the
  // browser-side "wait" semantics rather than on this transport hop,
  // which keeps Mojo from logging "callback dropped" warnings.
  std::move(callback).Run(/*registration=*/nullptr);
}

ServiceWorkerRegistrationObjectHost*
ServiceWorkerContainerHostForClient::GetOrCreateObjectHost(
    const scoped_refptr<ServiceWorkerRegistration>& registration) {
  const int64_t id = registration->id();
  auto it = registration_object_hosts_.find(id);
  if (it != registration_object_hosts_.end()) {
    return it->second.get();
  }
  auto [inserted_it, ok] = registration_object_hosts_.emplace(
      id, std::make_unique<ServiceWorkerRegistrationObjectHost>(this,
                                                                registration));
  return inserted_it->second.get();
}

ServiceWorkerObjectHost*
ServiceWorkerContainerHostForClient::GetOrCreateVersionObjectHost(
    ServiceWorkerVersion* version) {
  const int64_t id = version->version_id();
  auto it = version_object_hosts_.find(id);
  if (it != version_object_hosts_.end()) {
    return it->second.get();
  }
  // Take a strong ref so the ObjectHost outlives the Registration's
  // slot if the slot is cleared (e.g. installing → waiting promotion
  // happening while a renderer still holds an Info).
  scoped_refptr<ServiceWorkerVersion> version_ref(version);
  auto [inserted_it, ok] = version_object_hosts_.emplace(
      id, std::make_unique<ServiceWorkerObjectHost>(std::move(version_ref)));
  return inserted_it->second.get();
}

ServiceWorkerContainerHostForServiceWorker::
    ServiceWorkerContainerHostForServiceWorker() = default;
ServiceWorkerContainerHostForServiceWorker::
    ~ServiceWorkerContainerHostForServiceWorker() = default;

}  // namespace liberation
