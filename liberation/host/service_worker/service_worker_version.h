// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_VERSION_H_
#define LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_VERSION_H_

#include <stdint.h>

#include <memory>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted.h"
#include "base/observer_list.h"
#include "base/time/time.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/mojom/service_worker/dispatch_fetch_event_params.mojom-forward.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_event_status.mojom-shared.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_fetch_response_callback.mojom-forward.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_state.mojom.h"
#include "url/gurl.h"

namespace liberation {

class EmbeddedWorker;
class ServiceWorkerContext;

// One service-worker JavaScript context — a specific version of a
// Registration's worker script. Refcounted: Registration's
// installing/waiting/active slots hold strong refs, as do
// ServiceWorkerObjectHosts surfaced to renderers.
//
// Phase 4.10c (skeleton): the state machine runs end-to-end but no
// EmbeddedWorkerInstance is underneath — StartWorker / RunInstallEvent
// / RunActivateEvent post synthesized "success" callbacks. The
// version reaches ACTIVATED without a JS context ever starting; sites
// see register().then(reg => reg.active) resolve to a non-null worker
// that just can't actually run JS. EmbeddedWorker lands in 4.10d.
//
// blink.mojom.ServiceWorkerHost is implemented in 4.10d, when the
// worker thread comes up and calls InitializeGlobalScope to bind it.
// 4.10c never reaches that bind, so we don't inherit the mojom
// interface yet — adding it later is purely additive.
class ServiceWorkerVersion
    : public base::RefCounted<ServiceWorkerVersion> {
 public:
  enum class Status {
    NEW,         // Just created; no events dispatched yet.
    INSTALLING,  // Install event dispatched and being handled.
    INSTALLED,   // Install finished; awaiting activation.
    ACTIVATING,  // Activate event dispatched and being handled.
    ACTIVATED,   // Activated; ready to handle fetch / message events.
    REDUNDANT,   // Replaced or unregistered; no further work.
  };

  class Listener {
   public:
    virtual ~Listener() = default;
    virtual void OnVersionStateChanged(ServiceWorkerVersion* version) {}
  };

  using StatusCallback = base::OnceCallback<void(bool success)>;

  // `context` must outlive `this`. It's used to route the
  // EmbeddedWorker's client receiver to the renderer side at
  // StartWorker time.
  ServiceWorkerVersion(int64_t version_id,
                       int64_t registration_id,
                       const GURL& script_url,
                       const GURL& scope,
                       const blink::StorageKey& key,
                       ServiceWorkerContext* context);

  ServiceWorkerVersion(const ServiceWorkerVersion&) = delete;
  ServiceWorkerVersion& operator=(const ServiceWorkerVersion&) = delete;

  int64_t version_id() const { return version_id_; }
  int64_t registration_id() const { return registration_id_; }
  const GURL& script_url() const { return script_url_; }
  const GURL& scope() const { return scope_; }
  const blink::StorageKey& key() const { return key_; }
  Status status() const { return status_; }
  ServiceWorkerContext* context() const { return context_; }

  // Maps internal Status to the renderer-facing blink mojom enum.
  // Listeners need this for ServiceWorkerObjectInfo.state and for
  // ServiceWorkerObject::StateChanged dispatches.
  blink::mojom::ServiceWorkerState BlinkState() const;

  // Transitions the status. Idempotent if already at `status`; fires
  // listeners only on a real change. Asserts the transition is valid
  // (forward through the state machine, with REDUNDANT reachable
  // from anywhere).
  void SetStatus(Status status);

  void AddListener(Listener* listener);
  void RemoveListener(Listener* listener);

  // Bring-up: 4.10d.1 routes through an EmbeddedWorker that round-
  // trips startup callbacks via Mojo against a renderer-side stub
  // (no real worker thread yet). 4.10d.2 swaps the stub for real
  // Blink WebEmbeddedWorker integration without touching this
  // signature.
  void StartWorker(StatusCallback callback);

  // Ensures the worker is running, then invokes `callback` (Phase 4.10d.4).
  // If the worker is already RUNNING, runs synchronously with success=true;
  // otherwise starts (or, if a start is already in flight, queues behind it)
  // and runs `callback` with the start result. This is the restart-on-event
  // entry point: an event dispatched after the worker idled out transparently
  // boots a fresh worker first.
  void RunAfterStartWorker(StatusCallback callback);

  // Event dispatch (Phase 4.10d.3): real DispatchInstallEvent /
  // DispatchActivateEvent into the running worker, each routed through
  // RunAfterStartWorker so a stopped worker restarts to handle them. The
  // callback fires once the handler runs and event.waitUntil() settles.
  void RunInstallEvent(StatusCallback callback);
  void RunActivateEvent(StatusCallback callback);

  // Dispatches a fetch event into the worker (Phase 4.10e), starting it
  // first if needed. The worker's fetch handler responds via
  // `response_callback`; `finished` reports the event status once it settles
  // (kAborted if the worker fails to start).
  void DispatchFetchEvent(
      blink::mojom::DispatchFetchEventParamsPtr params,
      mojo::PendingRemote<blink::mojom::ServiceWorkerFetchResponseCallback>
          response_callback,
      base::OnceCallback<void(blink::mojom::ServiceWorkerEventStatus)> finished);

  // True iff the underlying worker is booted and RUNNING.
  bool IsRunning() const;

  // Adjusts the worker's idle delay (forwards to the EmbeddedWorker). Used
  // to force prompt idle teardown; no-op if the worker isn't running.
  void SetIdleDelay(base::TimeDelta delay);

  // Called by EmbeddedWorker when the worker thread has stopped (idle
  // termination or disconnect). Restarts the worker if events queued during
  // teardown, and fires the test-only stopped closure.
  void OnEmbeddedWorkerStopped();

  // Test-only: runs once the next time the worker stops.
  void SetStoppedClosureForTesting(base::OnceClosure closure) {
    stopped_closure_for_testing_ = std::move(closure);
  }

 private:
  friend class base::RefCounted<ServiceWorkerVersion>;
  ~ServiceWorkerVersion();

  // Called from StartWorker via EmbeddedWorker::Start callback.
  void OnEmbeddedWorkerStarted(StatusCallback callback, bool success);

  // Kicks off a worker start to drain pending_start_callbacks_.
  void StartWorkerForPendingCallbacks();
  // Runs every queued RunAfterStartWorker callback with `success`.
  void FlushPendingStartCallbacks(bool success);

  const int64_t version_id_;
  const int64_t registration_id_;
  const GURL script_url_;
  const GURL scope_;
  const blink::StorageKey key_;
  const raw_ptr<ServiceWorkerContext> context_;

  Status status_ = Status::NEW;

  // Owned per-Version; created on first StartWorker, destroyed when
  // we transition to REDUNDANT or the Version is dropped. nullptr
  // before any StartWorker call.
  std::unique_ptr<EmbeddedWorker> embedded_worker_;

  // Callbacks waiting for the worker to (re)start; see RunAfterStartWorker.
  // `starting_` guards against issuing a second concurrent start.
  std::vector<StatusCallback> pending_start_callbacks_;
  bool starting_ = false;

  base::OnceClosure stopped_closure_for_testing_;

  base::ObserverList<Listener>::Unchecked listeners_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_VERSION_H_
