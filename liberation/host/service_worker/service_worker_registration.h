// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_REGISTRATION_H_
#define LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_REGISTRATION_H_

#include <stdint.h>

#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/observer_list.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/mojom/service_worker/navigation_preload_state.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration_options.mojom.h"
#include "url/gurl.h"

namespace liberation {

class ServiceWorkerVersion;  // service_worker_version.h

// Browser-side representation of a single ServiceWorkerRegistration
// (one (origin, scope) pair). Refcounted: each
// ServiceWorkerRegistrationObjectHost that surfaces this registration
// to a renderer holds a strong ref; the ServiceWorkerContext also
// keeps the registration in its map until Unregister.
//
// Phase 4.10b (skeleton): version slots
// (installing_version / waiting_version / active_version) always
// return nullptr — Version objects land in 4.10c. The state machine
// stays at "NEW," so calling code that awaits any state transition
// (await reg.installing, await reg.active) hangs. Calls that just
// need a registration handle (register().then(reg => ...)) succeed.
//
// Listener interface mirrors upstream
// (//content/browser/service_worker/service_worker_registration.h):
// ServiceWorkerRegistrationObjectHost subscribes to forward state
// changes onto the renderer-side ServiceWorkerRegistrationObject
// remote. Methods that fire in later sub-phases are declared with
// no-op virtual defaults so today's empty-Notify paths compile.
class ServiceWorkerRegistration
    : public base::RefCounted<ServiceWorkerRegistration> {
 public:
  class Listener {
   public:
    virtual ~Listener() = default;
    virtual void OnVersionAttributesChanged(
        ServiceWorkerRegistration* registration,
        blink::mojom::ChangedServiceWorkerObjectsMaskPtr changed_mask) {}
    virtual void OnUpdateViaCacheChanged(
        ServiceWorkerRegistration* registration) {}
    virtual void OnRegistrationFailed(
        ServiceWorkerRegistration* registration) {}
    virtual void OnUpdateFound(ServiceWorkerRegistration* registration) {}
  };

  ServiceWorkerRegistration(
      const blink::mojom::ServiceWorkerRegistrationOptions& options,
      const blink::StorageKey& key,
      int64_t registration_id);

  ServiceWorkerRegistration(const ServiceWorkerRegistration&) = delete;
  ServiceWorkerRegistration& operator=(const ServiceWorkerRegistration&) =
      delete;

  int64_t id() const { return registration_id_; }
  const GURL& scope() const { return scope_; }
  const blink::StorageKey& key() const { return key_; }
  blink::mojom::ServiceWorkerUpdateViaCache update_via_cache() const {
    return update_via_cache_;
  }
  const blink::mojom::NavigationPreloadState& navigation_preload_state() const {
    return navigation_preload_state_;
  }

  // Version slots. Phase 4.10c populates these via Set*Version
  // mutators called from RegisterJob; before any Set* fires they're
  // null. installing/waiting are transient (held only while the
  // state machine is between phases); active is the steady-state
  // controller for the registration.
  ServiceWorkerVersion* installing_version() const {
    return installing_version_.get();
  }
  ServiceWorkerVersion* waiting_version() const {
    return waiting_version_.get();
  }
  ServiceWorkerVersion* active_version() const { return active_version_.get(); }

  // Slot mutators. Passing nullptr clears the slot. Each mutation
  // diff-fires OnVersionAttributesChanged with a ChangedMask that
  // tells listeners which slots actually moved — matches upstream's
  // ServiceWorkerRegistration::SetInstalling/Waiting/ActiveVersion
  // semantics, so RegistrationObjectHost can forward a precise
  // SetServiceWorkerObjects mojom call to the renderer.
  void SetInstallingVersion(scoped_refptr<ServiceWorkerVersion> version);
  void SetWaitingVersion(scoped_refptr<ServiceWorkerVersion> version);
  void SetActiveVersion(scoped_refptr<ServiceWorkerVersion> version);

  void AddListener(Listener* listener);
  void RemoveListener(Listener* listener);

  // Notify-side helpers for sub-phases that mutate state. 4.10c
  // primarily fires OnVersionAttributesChanged via the slot
  // mutators above; the explicit Notify* helpers below cover paths
  // where a slot doesn't change but listeners still need a kick
  // (registration failed before any version was attached, update
  // checker found a new script). 4.10c uses neither; 4.10d+ wires
  // them up.
  void NotifyRegistrationFailed();
  void NotifyUpdateFound();

 private:
  friend class base::RefCounted<ServiceWorkerRegistration>;
  ~ServiceWorkerRegistration();

  const int64_t registration_id_;
  const GURL scope_;
  const blink::StorageKey key_;
  const blink::mojom::ServiceWorkerUpdateViaCache update_via_cache_;
  blink::mojom::NavigationPreloadState navigation_preload_state_;

  scoped_refptr<ServiceWorkerVersion> installing_version_;
  scoped_refptr<ServiceWorkerVersion> waiting_version_;
  scoped_refptr<ServiceWorkerVersion> active_version_;

  base::ObserverList<Listener>::Unchecked listeners_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_REGISTRATION_H_
