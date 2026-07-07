// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_CONTEXT_H_
#define LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_CONTEXT_H_

#include <stdint.h>

#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "liberation/host/service_worker/service_worker_container_host.h"
#include "liberation/host/service_worker/service_worker_registration.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/mojom/service_worker/embedded_worker.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_container.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration_options.mojom.h"
#include "url/gurl.h"

namespace liberation {

class JobCoordinator;

// Central per-host state for the service-worker subsystem. Upstream
// names this ServiceWorkerContextCore (`//content/browser/service_
// worker/service_worker_context_core.{h,cc}`); we drop the "Core"
// suffix because the upstream split between the public "Wrapper" and
// the on-thread "Core" does not apply in a single-process tree.
//
// Phase 4.10b adds the in-memory registration store. Keyed two ways:
// - by registration_id for direct lookup;
// - by (StorageKey, scope) for the scope-matching queries Blink uses
//   (Register update-vs-create, GetRegistration, GetRegistrationsForKey).
// Registrations are refcounted; the context holds a strong ref to keep
// them alive even when no renderer-side ObjectHost references them.
// Unregister (4.10c) removes the context's ref; outstanding ObjectHosts
// then drop their final ref when their Mojo pipes close.
//
// Lifetime: process-lifetime, constructed in RuntimeInit. Threading:
// all access from the engine main thread (single-process).
class ServiceWorkerContext {
 public:
  ServiceWorkerContext();
  ServiceWorkerContext(const ServiceWorkerContext&) = delete;
  ServiceWorkerContext& operator=(const ServiceWorkerContext&) = delete;
  ~ServiceWorkerContext();

  // Bind a new ServiceWorkerContainerHost pipe (client-flavor). Called
  // from the broker binder registered in RuntimeInit.
  void BindContainerHostForClient(
      mojo::PendingReceiver<blink::mojom::ServiceWorkerContainerHost> receiver);

  // Registration store -------------------------------------------------

  // Job orchestration -------------------------------------------------

  JobCoordinator* job_coordinator() { return job_coordinator_.get(); }

  // Allocates a fresh registration_id. Monotonic, never reuses; starts
  // at 1 (0 / -1 are reserved as kInvalidServiceWorkerRegistrationId
  // sentinels in mojom).
  int64_t AllocateRegistrationId();

  // Allocates a fresh version_id. Same monotonic policy as
  // AllocateRegistrationId. Service-worker spec doesn't relate the
  // two id spaces; we keep separate counters.
  int64_t AllocateVersionId();

  // Hands a fresh PendingReceiver<EmbeddedWorkerInstanceClient> off
  // to the renderer-side implementation. 4.10d.1 routes to the
  // self-owned stub in embedded_worker_instance_client.cc; 4.10d.2
  // routes to a real EmbeddedWorkerInstanceClientImpl that boots a
  // Blink worker. Called by EmbeddedWorker's owner (typically
  // ServiceWorkerVersion via RegisterJob) after EmbeddedWorker
  // returns the receiver from Start().
  void BindEmbeddedWorkerInstanceClient(
      mojo::PendingReceiver<blink::mojom::EmbeddedWorkerInstanceClient>
          receiver);

  // Callback that binds a fresh URLLoaderFactory pipe to the host's
  // process-lifetime factory (Phase 4.7). Set once at bring-up from
  // RuntimeInit; the service-worker subsystem can't reach the factory
  // directly because liberation/host/service_worker is a peer GN target
  // that must not depend back on liberation/host.
  using URLLoaderFactoryBinder = base::RepeatingCallback<void(
      mojo::PendingReceiver<network::mojom::URLLoaderFactory>)>;
  void SetURLLoaderFactoryBinder(URLLoaderFactoryBinder binder) {
    url_loader_factory_binder_ = std::move(binder);
  }

  // Binds `receiver` to the host's URLLoaderFactory, used by a starting
  // worker for its top-level script fetch (and, for now, subresources).
  // No-op if no binder was installed.
  void BindScriptURLLoaderFactory(
      mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver);

  // Callback that hands a starting worker's DevToolsAgent endpoints to the
  // DevTools server (Phase 4.12c). Invoked from EmbeddedWorker::OnReadyFor-
  // Inspection. Set once at bring-up from RuntimeInit; like the URLLoader-
  // FactoryBinder, this indirection exists because liberation/host/devtools
  // and liberation/host/service_worker are sibling peer GN targets that must
  // not depend on each other. Unset (and a no-op) when the DevTools server is
  // not running (no --remote-debugging-port).
  using DevToolsAgentBinder = base::RepeatingCallback<void(
      const std::string& worker_id,
      const GURL& script_url,
      mojo::PendingRemote<blink::mojom::DevToolsAgent>,
      mojo::PendingReceiver<blink::mojom::DevToolsAgentHost>)>;
  void SetDevToolsAgentBinder(DevToolsAgentBinder binder) {
    devtools_agent_binder_ = std::move(binder);
  }

  // Routes a starting worker's DevToolsAgent endpoints to the DevTools server.
  // No-op if no binder was installed.
  void RegisterDevToolsAgent(
      const std::string& worker_id,
      const GURL& script_url,
      mojo::PendingRemote<blink::mojom::DevToolsAgent> agent,
      mojo::PendingReceiver<blink::mojom::DevToolsAgentHost> agent_host);

  // Returns the existing registration for (key, scope) if any, else
  // creates one with a fresh id and stores it. Matches upstream's
  // "register() upserts" semantics; 4.10c's RegisterJob will wrap this
  // with script-fetch + install orchestration. In 4.10b, the
  // returned registration always has null version slots.
  scoped_refptr<ServiceWorkerRegistration> RegisterForScope(
      const blink::mojom::ServiceWorkerRegistrationOptions& options,
      const blink::StorageKey& key);

  // Returns the registration whose scope is a prefix of `client_url`
  // under `key`, or nullptr. Longest-match wins among candidates —
  // matches upstream's "controller selection" rule.
  scoped_refptr<ServiceWorkerRegistration> FindRegistrationForClientUrl(
      const blink::StorageKey& key,
      const GURL& client_url);

  // Exact-scope lookup. Used by ContainerHost's GetRegistration when
  // the renderer passes the canonical scope rather than a client URL.
  scoped_refptr<ServiceWorkerRegistration> FindRegistrationForScope(
      const blink::StorageKey& key,
      const GURL& scope);

  // All registrations under `key`. Used by GetRegistrations().
  std::vector<scoped_refptr<ServiceWorkerRegistration>>
  GetRegistrationsForKey(const blink::StorageKey& key);

 private:
  std::unique_ptr<ServiceWorkerContainerHostForClient> client_container_host_;

  mojo::ReceiverSet<blink::mojom::ServiceWorkerContainerHost>
      container_host_receivers_;

  std::unique_ptr<JobCoordinator> job_coordinator_;

  // Installed by RuntimeInit; see SetURLLoaderFactoryBinder.
  URLLoaderFactoryBinder url_loader_factory_binder_;

  // Installed by RuntimeInit when DevTools is enabled; see
  // SetDevToolsAgentBinder.
  DevToolsAgentBinder devtools_agent_binder_;

  // Monotonic id allocators. Process-lifetime, since the store has no
  // persistence in v1.
  int64_t next_registration_id_ = 1;
  int64_t next_version_id_ = 1;

  // Primary store: id -> registration. Strong ref keeps registrations
  // alive while the context is alive.
  std::map<int64_t, scoped_refptr<ServiceWorkerRegistration>> registrations_;

  // Scope index: (key, scope) -> id. Updated atomically with
  // `registrations_`. Lets RegisterForScope upsert and
  // FindRegistrationForScope do O(log n) lookup.
  std::map<std::pair<blink::StorageKey, GURL>, int64_t> scope_index_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_CONTEXT_H_
