// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_CONTAINER_HOST_H_
#define LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_CONTAINER_HOST_H_

#include <stdint.h>

#include <map>
#include <memory>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_container.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_error_type.mojom.h"
#include "url/gurl.h"

namespace liberation {

class ServiceWorkerContext;
class ServiceWorkerObjectHost;
class ServiceWorkerRegistration;
class ServiceWorkerRegistrationObjectHost;
class ServiceWorkerVersion;

// In-process implementation of blink.mojom.ServiceWorkerContainerHost,
// the browser-side endpoint for `navigator.serviceWorker.*` (on client
// contexts) and `self.registration` (on SW execution contexts).
//
// The abstract base implements every method as a kAbort failure
// (4.10a default). Subclasses override the methods their container
// kind supports. In 4.10b only the For-Client variant lights up — it
// overrides Register / GetRegistration / GetRegistrations /
// GetRegistrationForReady against the in-memory registration store
// in ServiceWorkerContext. EnsureControllerServiceWorker and the
// associated-clone path stay kAbort until 4.10e / 4.10c respectively.
//
// In 4.10b only the For-Client variant is reachable from the broker.
// The For-ServiceWorker variant compiles but stays unconstructed until
// 4.10c/4.10d brings up actual worker execution contexts.
class ServiceWorkerContainerHost
    : public blink::mojom::ServiceWorkerContainerHost {
 public:
  ServiceWorkerContainerHost(const ServiceWorkerContainerHost&) = delete;
  ServiceWorkerContainerHost& operator=(const ServiceWorkerContainerHost&) =
      delete;
  ~ServiceWorkerContainerHost() override;

  // blink::mojom::ServiceWorkerContainerHost. kAbort by default —
  // ForClient overrides the registration-management subset.
  void Register(const GURL& script_url,
                blink::mojom::ServiceWorkerRegistrationOptionsPtr options,
                blink::mojom::FetchClientSettingsObjectPtr
                    outside_fetch_client_settings_object,
                RegisterCallback callback) override;
  void GetRegistration(const GURL& client_url,
                       GetRegistrationCallback callback) override;
  void GetRegistrations(GetRegistrationsCallback callback) override;
  void GetRegistrationForReady(
      GetRegistrationForReadyCallback callback) override;
  void EnsureControllerServiceWorker(
      mojo::PendingReceiver<blink::mojom::ControllerServiceWorker> receiver,
      blink::mojom::ControllerServiceWorkerPurpose purpose) override;
  void CloneContainerHost(
      mojo::PendingReceiver<blink::mojom::ServiceWorkerContainerHost>
          container_host) override;
  void HintToUpdateServiceWorker() override;
  void EnsureFileAccess(const std::vector<base::FilePath>& files,
                        EnsureFileAccessCallback callback) override;
  void OnExecutionReady() override;

 protected:
  ServiceWorkerContainerHost();
};

// Variant used by document and worker clients (windows / dedicated
// workers / shared workers). Holds a back-pointer to the
// ServiceWorkerContext that owns it, and a per-instance map of
// registration_id → ServiceWorkerRegistrationObjectHost so the same
// registration handed out twice reuses the same browser-side host
// (matching upstream's per-ContainerHost RegistrationObjectManager).
//
// Phase 4.10b: no per-binding origin yet. StorageKey for every
// Register/Get* call is derived from the URL the renderer passed in
// (script_url or client_url). The future LocalFrameClient adapter
// will supply the binding's true origin so cross-origin lookups
// behave correctly; 4.10b trades correctness here for being able to
// hand back real registration handles before the adapter lands.
class ServiceWorkerContainerHostForClient final
    : public ServiceWorkerContainerHost {
 public:
  explicit ServiceWorkerContainerHostForClient(ServiceWorkerContext* context);
  ~ServiceWorkerContainerHostForClient() override;

  // blink::mojom::ServiceWorkerContainerHost overrides backed by the
  // ServiceWorkerContext's registration store.
  void Register(const GURL& script_url,
                blink::mojom::ServiceWorkerRegistrationOptionsPtr options,
                blink::mojom::FetchClientSettingsObjectPtr
                    outside_fetch_client_settings_object,
                RegisterCallback callback) override;
  void GetRegistration(const GURL& client_url,
                       GetRegistrationCallback callback) override;
  void GetRegistrations(GetRegistrationsCallback callback) override;
  void GetRegistrationForReady(
      GetRegistrationForReadyCallback callback) override;

  // Returns the existing ObjectHost for `version` (keyed by
  // version_id) or creates a new one. Lifetime equals lifetime of
  // this ContainerHost (process-lifetime in v1). Called from
  // ServiceWorkerRegistrationObjectHost::CreateObjectInfo when
  // populating the installing/waiting/active version slots.
  ServiceWorkerObjectHost* GetOrCreateVersionObjectHost(
      ServiceWorkerVersion* version);

 private:
  // Returns the existing RegistrationObjectHost for `registration_id`
  // or creates a new one bound to `registration` and stores it. The
  // ObjectHost is owned by this ContainerHost; lifetime equals
  // lifetime of this ContainerHost.
  ServiceWorkerRegistrationObjectHost* GetOrCreateObjectHost(
      const scoped_refptr<ServiceWorkerRegistration>& registration);

  // Bridge: turns the async JobCoordinator callback (error, msg,
  // registration) into the mojom RegisterCallback (error, msg,
  // RegistrationObjectInfoPtr). Captured `callback` is the
  // pending Mojo callback bound to the open pipe.
  void OnRegisterJobComplete(
      RegisterCallback callback,
      blink::mojom::ServiceWorkerErrorType error,
      const std::string& error_msg,
      scoped_refptr<ServiceWorkerRegistration> registration);

  const raw_ptr<ServiceWorkerContext> context_;

  std::map<int64_t, std::unique_ptr<ServiceWorkerRegistrationObjectHost>>
      registration_object_hosts_;

  // Per-version object-host store. Owned by this ContainerHost so the
  // same version exposed to a renderer twice surfaces with one
  // browser-side ObjectHost identity.
  std::map<int64_t, std::unique_ptr<ServiceWorkerObjectHost>>
      version_object_hosts_;

  base::WeakPtrFactory<ServiceWorkerContainerHostForClient> weak_factory_{this};
};

// Variant used inside a service worker's own JS context, backing
// `self.registration`. Declared but not constructed in 4.10a — wiring
// it in requires the EmbeddedWorker bring-up from 4.10d.
class ServiceWorkerContainerHostForServiceWorker final
    : public ServiceWorkerContainerHost {
 public:
  ServiceWorkerContainerHostForServiceWorker();
  ~ServiceWorkerContainerHostForServiceWorker() override;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_CONTAINER_HOST_H_
