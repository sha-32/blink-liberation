// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_REGISTRATION_OBJECT_HOST_H_
#define LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_REGISTRATION_OBJECT_HOST_H_

#include <string>

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "liberation/host/service_worker/service_worker_registration.h"
#include "mojo/public/cpp/bindings/associated_receiver_set.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "third_party/blink/public/mojom/loader/fetch_client_settings_object.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration.mojom.h"

namespace liberation {

class ServiceWorkerContainerHostForClient;

// In-process impl of blink.mojom.ServiceWorkerRegistrationObjectHost.
// One ObjectHost per (ContainerHost, Registration) pair — the
// ContainerHost-for-Client owns the map. Holds a strong ref on the
// Registration so it outlives every renderer-side handle.
//
// Phase 4.10b (skeleton): CreateObjectInfo() is real; Update,
// Unregister, EnableNavigationPreload, GetNavigationPreloadState,
// SetNavigationPreloadHeader all return kAbort. They get real impls
// in 4.10c (Update / Unregister via JobCoordinator) and a future
// nav-preload sub-phase respectively.
//
// Subscribes to Registration::Listener so future version-state
// transitions are forwarded to the renderer-side
// ServiceWorkerRegistrationObject via |remote_registration_|. In
// 4.10b no transitions ever fire — there are no versions to
// transition — so the listener overrides are correct but cold.
//
// Mojo handles are associated (matching mojom). 4.10b does not depend
// on the associated endpoints actually flowing — the LocalFrameClient
// gap (open question #1 in the design doc) means the receivers never
// connect to a real renderer until 4.10f's smoke-test workaround
// or a real renderer adapter lands.
class ServiceWorkerRegistrationObjectHost
    : public blink::mojom::ServiceWorkerRegistrationObjectHost,
      public ServiceWorkerRegistration::Listener {
 public:
  // `container_host` owns this ObjectHost (lifetime nesting), and is
  // used to mint ServiceWorkerObjectInfo for the version slots — the
  // per-version ObjectHosts live on the ContainerHost so they
  // outlive an individual RegistrationObjectInfo. May be nullptr in
  // the tests that don't exercise the version-info path.
  ServiceWorkerRegistrationObjectHost(
      ServiceWorkerContainerHostForClient* container_host,
      scoped_refptr<ServiceWorkerRegistration> registration);

  ServiceWorkerRegistrationObjectHost(
      const ServiceWorkerRegistrationObjectHost&) = delete;
  ServiceWorkerRegistrationObjectHost& operator=(
      const ServiceWorkerRegistrationObjectHost&) = delete;

  ~ServiceWorkerRegistrationObjectHost() override;

  // Establishes a new mojo connection and packages the
  // browser-process state Blink needs to construct its
  // ServiceWorkerRegistration JS object.
  blink::mojom::ServiceWorkerRegistrationObjectInfoPtr CreateObjectInfo();

  ServiceWorkerRegistration* registration() { return registration_.get(); }

 private:
  // ServiceWorkerRegistration::Listener.
  void OnVersionAttributesChanged(
      ServiceWorkerRegistration* registration,
      blink::mojom::ChangedServiceWorkerObjectsMaskPtr changed_mask) override;
  void OnUpdateViaCacheChanged(
      ServiceWorkerRegistration* registration) override;
  void OnRegistrationFailed(
      ServiceWorkerRegistration* registration) override;
  void OnUpdateFound(ServiceWorkerRegistration* registration) override;

  // blink::mojom::ServiceWorkerRegistrationObjectHost.
  void Update(blink::mojom::FetchClientSettingsObjectPtr
                  outside_fetch_client_settings_object,
              UpdateCallback callback) override;
  void Unregister(UnregisterCallback callback) override;
  void EnableNavigationPreload(
      bool enable,
      EnableNavigationPreloadCallback callback) override;
  void GetNavigationPreloadState(
      GetNavigationPreloadStateCallback callback) override;
  void SetNavigationPreloadHeader(
      const std::string& value,
      SetNavigationPreloadHeaderCallback callback) override;

  // Helper: emits a ServiceWorkerObjectInfo for `version` (null →
  // nullptr). Routes through container_host_'s per-version object
  // manager so the same version exposed twice reuses one ObjectHost.
  blink::mojom::ServiceWorkerObjectInfoPtr CreateObjectInfoForVersion(
      ServiceWorkerVersion* version);

  const raw_ptr<ServiceWorkerContainerHostForClient> container_host_;
  const scoped_refptr<ServiceWorkerRegistration> registration_;

  mojo::AssociatedReceiverSet<blink::mojom::ServiceWorkerRegistrationObjectHost>
      receivers_;
  // Browser→renderer side. Rebinds with a fresh endpoint each
  // CreateObjectInfo() call, matching upstream's "one live remote per
  // renderer view of this registration" semantics.
  mojo::AssociatedRemote<blink::mojom::ServiceWorkerRegistrationObject>
      remote_registration_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_REGISTRATION_OBJECT_HOST_H_
