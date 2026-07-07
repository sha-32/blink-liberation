// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/service_worker/service_worker_registration.h"

#include <utility>

#include "liberation/host/service_worker/service_worker_version.h"

namespace liberation {

ServiceWorkerRegistration::ServiceWorkerRegistration(
    const blink::mojom::ServiceWorkerRegistrationOptions& options,
    const blink::StorageKey& key,
    int64_t registration_id)
    : registration_id_(registration_id),
      scope_(options.scope),
      key_(key),
      update_via_cache_(options.update_via_cache),
      navigation_preload_state_(/*enabled=*/false,
                                /*header=*/"true") {}

ServiceWorkerRegistration::~ServiceWorkerRegistration() = default;

namespace {

blink::mojom::ChangedServiceWorkerObjectsMaskPtr MakeMask(bool installing,
                                                          bool waiting,
                                                          bool active) {
  return blink::mojom::ChangedServiceWorkerObjectsMask::New(installing, waiting,
                                                            active);
}

}  // namespace

void ServiceWorkerRegistration::SetInstallingVersion(
    scoped_refptr<ServiceWorkerVersion> version) {
  if (installing_version_ == version) {
    return;
  }
  installing_version_ = std::move(version);
  for (auto& listener : listeners_) {
    listener.OnVersionAttributesChanged(
        this, MakeMask(/*installing=*/true, /*waiting=*/false,
                       /*active=*/false));
  }
}

void ServiceWorkerRegistration::SetWaitingVersion(
    scoped_refptr<ServiceWorkerVersion> version) {
  if (waiting_version_ == version) {
    return;
  }
  waiting_version_ = std::move(version);
  for (auto& listener : listeners_) {
    listener.OnVersionAttributesChanged(
        this, MakeMask(/*installing=*/false, /*waiting=*/true,
                       /*active=*/false));
  }
}

void ServiceWorkerRegistration::SetActiveVersion(
    scoped_refptr<ServiceWorkerVersion> version) {
  if (active_version_ == version) {
    return;
  }
  active_version_ = std::move(version);
  for (auto& listener : listeners_) {
    listener.OnVersionAttributesChanged(
        this, MakeMask(/*installing=*/false, /*waiting=*/false,
                       /*active=*/true));
  }
}

void ServiceWorkerRegistration::AddListener(Listener* listener) {
  listeners_.AddObserver(listener);
}

void ServiceWorkerRegistration::RemoveListener(Listener* listener) {
  listeners_.RemoveObserver(listener);
}

void ServiceWorkerRegistration::NotifyRegistrationFailed() {
  for (auto& listener : listeners_) {
    listener.OnRegistrationFailed(this);
  }
}

void ServiceWorkerRegistration::NotifyUpdateFound() {
  for (auto& listener : listeners_) {
    listener.OnUpdateFound(this);
  }
}

}  // namespace liberation
