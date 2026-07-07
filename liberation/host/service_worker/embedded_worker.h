// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SERVICE_WORKER_EMBEDDED_WORKER_H_
#define LIBERATION_HOST_SERVICE_WORKER_EMBEDDED_WORKER_H_

#include <stdint.h>

#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/unguessable_token.h"
#include "mojo/public/cpp/bindings/associated_receiver.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "third_party/blink/public/mojom/devtools/console_message.mojom.h"
#include "third_party/blink/public/mojom/devtools/devtools_agent.mojom.h"
#include "third_party/blink/public/mojom/service_worker/embedded_worker.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker.mojom.h"
#include "third_party/blink/public/mojom/use_counter/metrics/web_feature.mojom.h"
#include "url/gurl.h"

namespace liberation {

class ServiceWorkerVersion;

// Browser-side controller for a single in-process service-worker
// execution context. Owns the Mojo pipes that talk to the
// renderer-side EmbeddedWorkerInstanceClient: a master
// blink::mojom::EmbeddedWorkerInstanceClient remote (Start/Stop), a
// service_worker remote for dispatching events into the worker, and
// an associated EmbeddedWorkerInstanceHost receiver that observes
// renderer-side status updates (OnStarted, OnStopped, etc.).
//
// Phase 4.10d.2: the renderer-side EmbeddedWorkerInstanceClient is a
// real EmbeddedWorkerInstanceClientImpl that boots a Blink
// WebEmbeddedWorker. Start() builds the EmbeddedWorkerStartParams (with
// a real script_loader_factory_remote wired to the host URLLoaderFactory)
// and then sends InitializeGlobalScope to unblock script evaluation. The
// renderer fetches the top-level script over the network and evaluates it
// in V8; OnStarted then reflects real script-evaluation completion.
// Install/activate event dispatch into the running worker is 4.10d.3.
//
// Lifecycle: created on demand by ServiceWorkerVersion::StartWorker;
// destroyed on Stop()/OnStopped or when the owning Version goes away.
// One EmbeddedWorker per running Version. The status() field tracks
// the same state machine the upstream EmbeddedWorkerInstance uses,
// minus the process-allocation phases (we're single-process).
class EmbeddedWorker : public blink::mojom::EmbeddedWorkerInstanceHost {
 public:
  enum class Status {
    STOPPED,    // Initial / post-stop. Mojo pipes unbound.
    STARTING,   // StartWorker sent; awaiting OnStarted from renderer.
    RUNNING,    // OnStarted received; worker is alive.
    STOPPING,   // StopWorker sent; awaiting OnStopped from renderer.
  };

  using StatusCallback = base::OnceCallback<void(bool success)>;

  // `version` must outlive `this`. EmbeddedWorker holds a raw_ptr —
  // the owning Version is responsible for ordering destruction.
  explicit EmbeddedWorker(ServiceWorkerVersion* version);

  EmbeddedWorker(const EmbeddedWorker&) = delete;
  EmbeddedWorker& operator=(const EmbeddedWorker&) = delete;

  ~EmbeddedWorker() override;

  Status status() const { return status_; }

  // Begins worker startup. Returns the pending receiver for the
  // renderer-side EmbeddedWorkerInstanceClient — the caller is
  // responsible for routing it to whatever boots the worker
  // (ServiceWorkerContext's stub in 4.10d.1, a real
  // EmbeddedWorkerInstanceClientImpl in 4.10d.2). `callback` fires
  // with success=true once OnStarted arrives, or success=false if
  // the renderer disconnects before OnStarted. Calling Start() in
  // any state other than STOPPED is a programming error and DCHECKs.
  mojo::PendingReceiver<blink::mojom::EmbeddedWorkerInstanceClient> Start(
      StatusCallback callback);

  // Begins worker teardown. `callback` fires when OnStopped arrives
  // or the renderer disconnects. Calling Stop() when STOPPED is a
  // no-op; otherwise transitions through STOPPING.
  void Stop(StatusCallback callback);

  // Dispatches the lifecycle events into the running worker over the
  // service_worker_remote_ pipe (Phase 4.10d.3). Each `callback` fires
  // once the event handler has run AND any promise passed to
  // event.waitUntil() has settled — Blink only invokes the Mojo reply at
  // that point, so observing waitUntil is automatic. `success` is true
  // iff the renderer reported ServiceWorkerEventStatus::COMPLETED.
  // Calling these when the worker is not RUNNING fails fast (success=
  // false). Fetch/message event dispatch lands in later sub-phases.
  void DispatchInstallEvent(StatusCallback callback);
  void DispatchActivateEvent(StatusCallback callback);

  // Dispatches a fetch event into the running worker (Phase 4.10e). The
  // worker's fetch handler responds via `response_callback`
  // (ServiceWorkerFetchResponseCallback); `callback` fires with the overall
  // event status once the handler's waitUntil/respondWith settle. Caller
  // must ensure the worker is RUNNING (fails fast with kAborted otherwise).
  void DispatchFetchEventForMainResource(
      blink::mojom::DispatchFetchEventParamsPtr params,
      mojo::PendingRemote<blink::mojom::ServiceWorkerFetchResponseCallback>
          response_callback,
      base::OnceCallback<void(blink::mojom::ServiceWorkerEventStatus)> callback);

  // Sets the renderer-side idle delay (Phase 4.10d.4): how long the worker
  // sits with no inflight events before its idle timer asks the browser to
  // terminate it (RequestTermination). Set to the default on start; the
  // owning Version can shorten it (e.g. to zero) to force prompt teardown.
  // No-op unless the worker is RUNNING.
  void SetIdleDelay(base::TimeDelta delay);

 private:
  // blink::mojom::EmbeddedWorkerInstanceHost. The renderer calls
  // these as the worker progresses through its startup / runtime /
  // shutdown phases. Most are observed but otherwise no-op in
  // 4.10d.1; 4.10d.4 wires the idle-timeout side via
  // RequestTermination.
  void RequestTermination(RequestTerminationCallback callback) override;
  void CountFeature(blink::mojom::WebFeature feature) override;
  void OnReadyForInspection(
      mojo::PendingRemote<blink::mojom::DevToolsAgent> agent,
      mojo::PendingReceiver<blink::mojom::DevToolsAgentHost> agent_host)
      override;
  void OnScriptLoaded() override;
  void OnScriptEvaluationStart() override;
  void OnStarted(blink::mojom::ServiceWorkerStartStatus status,
                 blink::mojom::ServiceWorkerFetchHandlerType fetch_handler_type,
                 bool has_hid_event_handlers,
                 bool has_usb_event_handlers,
                 int32_t thread_id,
                 blink::mojom::EmbeddedWorkerStartTimingPtr start_timing)
      override;
  void OnReportException(const std::u16string& error_message,
                         int32_t line_number,
                         int32_t column_number,
                         const GURL& source_url) override;
  void OnReportConsoleMessage(blink::mojom::ConsoleMessageSource source,
                              blink::mojom::ConsoleMessageLevel message_level,
                              const std::u16string& message,
                              int32_t line_number,
                              const GURL& source_url) override;
  void OnStopped() override;

  // Construct the params we hand to EmbeddedWorkerInstanceClient::
  // StartWorker. Allocates the Mojo endpoints (service_worker
  // receiver, instance_host associated receiver, controller
  // receiver, provider_info pieces) and stores the browser-side
  // halves on `this`. The returned StartParamsPtr is single-use.
  blink::mojom::EmbeddedWorkerStartParamsPtr BuildStartParams();

  // Mints a fresh URLLoaderFactory remote bound to the host's
  // process-lifetime factory (via the Version's ServiceWorkerContext).
  // Used for the worker's top-level script fetch and subresource bundle.
  // Returns an unbound remote if the context has no factory binder
  // installed — the script fetch then fails fast.
  mojo::PendingRemote<network::mojom::URLLoaderFactory>
  MintURLLoaderFactory();

  // Sends blink.mojom.ServiceWorker.InitializeGlobalScope to the renderer.
  // This is required to unblock the worker's top-level script evaluation
  // (Blink pauses evaluation until the global scope is initialized). The
  // message queues on `service_worker_remote_` until the renderer binds
  // the ServiceWorker receiver in WorkerContextStarted. 4.10d.2 sends
  // minimal, mostly-dangling object handles — enough to evaluate the
  // script; real self.registration / self.serviceWorker plumbing is
  // 4.10d.3+.
  void InitializeGlobalScope();

  // Called when the renderer-side client disconnects unexpectedly.
  // Surfaces as failure of any pending Start/Stop callback and
  // transitions back to STOPPED.
  void OnClientDisconnect();

  const raw_ptr<ServiceWorkerVersion> version_;
  Status status_ = Status::STOPPED;

  // Unique token identifying this worker to DevTools. Minted in BuildParams
  // (sent to the renderer as StartParams.devtools_worker_token) and reused as
  // the CDP target id when OnReadyForInspection surfaces the agent (4.12c).
  base::UnguessableToken devtools_worker_token_;

  // Number of events dispatched into the worker whose reply (handler run +
  // waitUntil settled) hasn't arrived yet. RequestTermination refuses to
  // terminate while this is non-zero, so an idle-timeout race can't tear
  // the worker down mid-event.
  int inflight_events_ = 0;

  // Set during Start(); fired on OnStarted (success) or
  // OnClientDisconnect (failure).
  StatusCallback start_callback_;
  // Set during Stop(); fired on OnStopped or OnClientDisconnect.
  StatusCallback stop_callback_;

  // Master pipe to the renderer-side EmbeddedWorkerInstanceClient.
  // Bound at the start of Start(); reset on OnStopped.
  mojo::Remote<blink::mojom::EmbeddedWorkerInstanceClient> client_;

  // Browser-side endpoint of the service_worker pipe. Receiver is
  // sent across in StartParams; the renderer (stub or real Blink)
  // binds the receiver end. The Remote stays here for event
  // dispatch (4.10d.3+).
  mojo::Remote<blink::mojom::ServiceWorker> service_worker_remote_;

  // Browser-side receiver for status updates from the renderer.
  // Bound in BuildStartParams via InitWithNewEndpointAndPassReceiver
  // on the params.instance_host field.
  mojo::AssociatedReceiver<blink::mojom::EmbeddedWorkerInstanceHost>
      instance_host_receiver_{this};

  base::WeakPtrFactory<EmbeddedWorker> weak_factory_{this};
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SERVICE_WORKER_EMBEDDED_WORKER_H_
