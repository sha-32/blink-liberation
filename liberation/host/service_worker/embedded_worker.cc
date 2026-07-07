// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/service_worker/embedded_worker.h"

#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/time/time.h"
#include "base/unguessable_token.h"
#include "liberation/host/service_worker/service_worker_context.h"
#include "liberation/host/service_worker/service_worker_version.h"
#include "mojo/public/cpp/bindings/pending_associated_receiver.h"
#include "mojo/public/cpp/bindings/pending_associated_remote.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "services/network/public/mojom/referrer_policy.mojom.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "third_party/blink/public/common/tokens/tokens.h"
#include "third_party/blink/public/mojom/associated_interfaces/associated_interfaces.mojom.h"
#include "third_party/blink/public/mojom/frame/policy_container.mojom.h"
#include "third_party/blink/public/mojom/service_worker/dispatch_fetch_event_params.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_fetch_response_callback.mojom.h"
#include "third_party/blink/public/mojom/loader/fetch_client_settings_object.mojom.h"
#include "third_party/blink/public/common/loader/url_loader_factory_bundle.h"
#include "third_party/blink/public/mojom/loader/url_loader_factory_bundle.mojom.h"
#include "third_party/blink/public/mojom/renderer_preferences.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_ancestor_frame_type.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_container.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_object.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_provider.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration.mojom.h"
#include "third_party/blink/public/mojom/user_agent/user_agent_metadata.mojom.h"
#include "third_party/blink/public/mojom/worker/subresource_loader_updater.mojom.h"

namespace liberation {

EmbeddedWorker::EmbeddedWorker(ServiceWorkerVersion* version)
    : version_(version) {}

EmbeddedWorker::~EmbeddedWorker() = default;

mojo::PendingReceiver<blink::mojom::EmbeddedWorkerInstanceClient>
EmbeddedWorker::Start(StatusCallback callback) {
  DCHECK_EQ(status_, Status::STOPPED);
  status_ = Status::STARTING;
  start_callback_ = std::move(callback);

  // Bind the master pipe to the renderer-side
  // EmbeddedWorkerInstanceClient. The receiver-end is returned to
  // the caller, which plugs it into a stub (4.10d.1) or real
  // EmbeddedWorkerInstanceClientImpl (4.10d.2). The StartWorker
  // message we send below queues on the Remote until the Receiver
  // is bound — Mojo flushes the queue at that point.
  mojo::PendingReceiver<blink::mojom::EmbeddedWorkerInstanceClient>
      client_receiver = client_.BindNewPipeAndPassReceiver();
  client_.set_disconnect_handler(base::BindOnce(
      &EmbeddedWorker::OnClientDisconnect, weak_factory_.GetWeakPtr()));

  blink::mojom::EmbeddedWorkerStartParamsPtr params = BuildStartParams();
  client_->StartWorker(std::move(params));

  // Unblock script evaluation. The message queues on the
  // service_worker_remote_ master pipe (bound in BuildStartParams) until
  // the renderer binds the ServiceWorker receiver in WorkerContextStarted.
  InitializeGlobalScope();

  return client_receiver;
}

void EmbeddedWorker::Stop(StatusCallback callback) {
  if (status_ == Status::STOPPED) {
    // Stop on already-stopped is a no-op success; the upstream
    // behavior is the same so we match it.
    std::move(callback).Run(true);
    return;
  }
  status_ = Status::STOPPING;
  stop_callback_ = std::move(callback);
  if (client_) {
    client_->StopWorker();
  }
}

void EmbeddedWorker::DispatchInstallEvent(StatusCallback callback) {
  if (status_ != Status::RUNNING || !service_worker_remote_) {
    std::move(callback).Run(/*success=*/false);
    return;
  }
  ++inflight_events_;
  service_worker_remote_->DispatchInstallEvent(base::BindOnce(
      [](base::WeakPtr<EmbeddedWorker> self, StatusCallback callback,
         blink::mojom::ServiceWorkerEventStatus status,
         uint32_t /*fetch_count*/) {
        if (self) {
          --self->inflight_events_;
        }
        std::move(callback).Run(
            status == blink::mojom::ServiceWorkerEventStatus::COMPLETED);
      },
      weak_factory_.GetWeakPtr(), std::move(callback)));
}

void EmbeddedWorker::DispatchActivateEvent(StatusCallback callback) {
  if (status_ != Status::RUNNING || !service_worker_remote_) {
    std::move(callback).Run(/*success=*/false);
    return;
  }
  ++inflight_events_;
  service_worker_remote_->DispatchActivateEvent(base::BindOnce(
      [](base::WeakPtr<EmbeddedWorker> self, StatusCallback callback,
         blink::mojom::ServiceWorkerEventStatus status) {
        if (self) {
          --self->inflight_events_;
        }
        std::move(callback).Run(
            status == blink::mojom::ServiceWorkerEventStatus::COMPLETED);
      },
      weak_factory_.GetWeakPtr(), std::move(callback)));
}

void EmbeddedWorker::DispatchFetchEventForMainResource(
    blink::mojom::DispatchFetchEventParamsPtr params,
    mojo::PendingRemote<blink::mojom::ServiceWorkerFetchResponseCallback>
        response_callback,
    base::OnceCallback<void(blink::mojom::ServiceWorkerEventStatus)> callback) {
  if (status_ != Status::RUNNING || !service_worker_remote_) {
    std::move(callback).Run(blink::mojom::ServiceWorkerEventStatus::ABORTED);
    return;
  }
  ++inflight_events_;
  service_worker_remote_->DispatchFetchEventForMainResource(
      std::move(params), std::move(response_callback),
      base::BindOnce(
          [](base::WeakPtr<EmbeddedWorker> self,
             base::OnceCallback<void(blink::mojom::ServiceWorkerEventStatus)>
                 callback,
             blink::mojom::ServiceWorkerEventStatus status) {
            if (self) {
              --self->inflight_events_;
            }
            std::move(callback).Run(status);
          },
          weak_factory_.GetWeakPtr(), std::move(callback)));
}

void EmbeddedWorker::SetIdleDelay(base::TimeDelta delay) {
  if (status_ == Status::RUNNING && service_worker_remote_) {
    service_worker_remote_->SetIdleDelay(delay);
  }
}

blink::mojom::EmbeddedWorkerStartParamsPtr EmbeddedWorker::BuildStartParams() {
  auto params = blink::mojom::EmbeddedWorkerStartParams::New();
  params->service_worker_version_id = version_->version_id();
  params->scope = version_->scope();
  params->script_url = version_->script_url();
  params->script_type = blink::mojom::ScriptType::kClassic;

  // FetchClientSettingsObject — the worker needs a non-null one to
  // do its top-level script fetch. policy_container_policies is a
  // non-nullable struct field; mirror upstream's default (a fresh
  // PolicyContainerPolicies with the default referrer policy) so the
  // message passes Mojo serialization validation. See
  // content/browser/service_worker/embedded_worker_instance.cc.
  params->outside_fetch_client_settings_object =
      blink::mojom::FetchClientSettingsObject::New(
          []() {
            auto policies = blink::mojom::PolicyContainerPolicies::New();
            policies->referrer_policy =
                network::mojom::ReferrerPolicy::kDefault;
            return policies;
          }(),
          /*outgoing_referrer=*/version_->script_url(),
          blink::mojom::InsecureRequestsPolicy::kDoNotUpgrade);

  params->user_agent = std::string();
  params->ua_metadata = blink::UserAgentMetadata();
  params->service_worker_route_id = 0;
  devtools_worker_token_ = base::UnguessableToken::Create();
  params->devtools_worker_token = devtools_worker_token_;
  params->script_url_to_skip_throttling = GURL();
  params->wait_for_debugger = false;
  params->is_installed = false;
  params->renderer_preferences = blink::RendererPreferences();

  // service_worker_receiver: hand the renderer the receiver end of
  // a fresh ServiceWorker pipe; we keep the Remote for event
  // dispatch in 4.10d.3+.
  params->service_worker_receiver =
      service_worker_remote_.BindNewPipeAndPassReceiver();

  // interface_provider: upstream uses this for the worker to ask
  // the browser process for arbitrary services. We don't surface
  // any; allocate a fresh pair and drop the remote end so the
  // receiver is valid but isolated.
  {
    mojo::PendingRemote<service_manager::mojom::InterfaceProvider> tmp;
    params->interface_provider = tmp.InitWithNewPipeAndPassReceiver();
  }

  // controller_receiver: handed across for the worker to be
  // controllees' controller. v1 has no controllees yet.
  {
    mojo::PendingRemote<blink::mojom::ControllerServiceWorker> tmp;
    params->controller_receiver = tmp.InitWithNewPipeAndPassReceiver();
  }

  params->installed_scripts_info = nullptr;

  // instance_host: pending_associated_remote that flows to the
  // renderer; we keep the receiver-end and bind our self-receiver.
  instance_host_receiver_.Bind(
      params->instance_host.InitWithNewEndpointAndPassReceiver());

  // provider_info: required struct. host_remote is the
  // associated-remote ContainerHost handle that the renderer-side
  // would use to talk back to the browser; the mojom comment notes
  // "No methods on |host_remote| are called, but it's needed to
  // keep the host implementation in the browser process alive."
  // In liberation the ContainerHost is process-lifetime, so
  // dropping the receiver is safe — the keep-alive contract is
  // already satisfied.
  params->provider_info =
      blink::mojom::ServiceWorkerProviderInfoForStartWorker::New();
  {
    mojo::PendingAssociatedReceiver<blink::mojom::ServiceWorkerContainerHost>
        host_receiver = params->provider_info->host_remote
                            .InitWithNewEndpointAndPassReceiver();
    // Drop host_receiver; see comment above.
    (void)host_receiver;
  }
  // script_loader_factory_remote: the renderer fetches the worker's
  // top-level script through this. Wire it to the host URLLoaderFactory
  // (Phase 4.7) so a real script load happens. The renderer side
  // (ServiceWorkerContextClient::CreateWorkerFetchContext) wraps this
  // into the WebServiceWorkerFetchContext's script loader.
  params->provider_info->script_loader_factory_remote = MintURLLoaderFactory();
  params->provider_info->cache_storage = mojo::NullRemote();
  // browser_interface_broker: non-optional. Hand a fresh, dangling
  // pair — the renderer side keeps the remote, no one binds the
  // receiver. 4.10d.2's renderer-side will instead wire this
  // through Platform::GetBrowserInterfaceBroker().
  {
    mojo::PendingReceiver<blink::mojom::BrowserInterfaceBroker> broker_receiver;
    params->provider_info->browser_interface_broker =
        mojo::PendingRemote<blink::mojom::BrowserInterfaceBroker>();
    auto pending_recv = params->provider_info->browser_interface_broker
                            .InitWithNewPipeAndPassReceiver();
    (void)pending_recv;
  }

  // content_settings_proxy: non-optional pending_remote.
  {
    mojo::PendingReceiver<blink::mojom::WorkerContentSettingsProxy> tmp;
    params->content_settings_proxy = mojo::PendingRemote<
        blink::mojom::WorkerContentSettingsProxy>();
    auto pending_recv = params->content_settings_proxy
                            .InitWithNewPipeAndPassReceiver();
    (void)pending_recv;
  }

  // preference_watcher_receiver: drop side discarded.
  {
    mojo::PendingRemote<blink::mojom::RendererPreferenceWatcher> tmp;
    params->preference_watcher_receiver =
        tmp.InitWithNewPipeAndPassReceiver();
  }

  // subresource_loader_factories: required, and the renderer-side
  // ServiceWorkerContextClient needs a valid default factory in the
  // bundle. Point it at the host URLLoaderFactory. The 4.10d.2 smoke
  // test doesn't drive subresource fetches, but the worker's fetch
  // context construction requires a non-null default factory.
  {
    auto bundle = std::make_unique<blink::PendingURLLoaderFactoryBundle>();
    bundle->pending_default_factory() = MintURLLoaderFactory();
    params->subresource_loader_factories = std::move(bundle);
  }

  // subresource_loader_updater: drop the remote side.
  {
    mojo::PendingRemote<blink::mojom::SubresourceLoaderUpdater> tmp;
    params->subresource_loader_updater =
        tmp.InitWithNewPipeAndPassReceiver();
  }

  params->service_worker_token = blink::ServiceWorkerToken();
  params->ukm_source_id = 0;
  params->main_script_load_params = nullptr;
  params->policy_container = nullptr;
  params->storage_key = version_->key();
  params->cors_exempt_header_list = std::vector<std::string>();
  // coep_reporting_observer / dip_reporting_observer are mojom
  // pending_receiver<X>?  — typemapped to PendingReceiver<X>
  // (default-constructed = invalid = null on the wire). Leave the
  // default; both already represent "no observer."
  params->cross_origin_isolated = false;

  return params;
}

mojo::PendingRemote<network::mojom::URLLoaderFactory>
EmbeddedWorker::MintURLLoaderFactory() {
  mojo::PendingRemote<network::mojom::URLLoaderFactory> remote;
  if (version_->context()) {
    version_->context()->BindScriptURLLoaderFactory(
        remote.InitWithNewPipeAndPassReceiver());
  }
  return remote;
}

void EmbeddedWorker::InitializeGlobalScope() {
  // Associated interfaces carried as top-level arguments over the
  // (non-associated) service_worker_remote_ master pipe must be sent while
  // still "pending association"; the peer we keep is enabled for
  // unassociated usage AFTER the message is serialized. Enabling a peer
  // associates both ends of the pair, so doing it before the send would
  // make the sent end fail serialization (crbug DCHECK in
  // interface_serialization.h). We don't implement ServiceWorkerHost /
  // AssociatedInterfaceProvider / the object hosts yet (4.10d.3+), so the
  // kept ends are enabled and then dropped — the renderer gets valid
  // handles that simply disconnect if used, which is enough to evaluate
  // the worker script. Mirrors the upstream ordering in
  // content/.../web_embedded_worker_impl_test.cc's
  // MockServiceWorkerContextClient::WorkerContextStarted.

  // service_worker_host (send remote, keep+enable receiver).
  mojo::PendingAssociatedRemote<blink::mojom::ServiceWorkerHost>
      service_worker_host;
  auto service_worker_host_receiver =
      service_worker_host.InitWithNewEndpointAndPassReceiver();

  // associated_interfaces_to_browser (send remote, keep+enable receiver).
  mojo::PendingAssociatedRemote<blink::mojom::AssociatedInterfaceProvider>
      associated_interfaces_to_browser;
  auto associated_interfaces_to_browser_receiver =
      associated_interfaces_to_browser.InitWithNewEndpointAndPassReceiver();

  // associated_interfaces_from_browser (send receiver, keep+enable remote).
  mojo::PendingAssociatedRemote<blink::mojom::AssociatedInterfaceProvider>
      associated_interfaces_from_browser;
  auto associated_interfaces_from_browser_receiver =
      associated_interfaces_from_browser.InitWithNewEndpointAndPassReceiver();

  // Registration object handle for self.registration. Minimal: the
  // renderer can read scope/id but the host endpoints are not serviced.
  auto registration_info =
      blink::mojom::ServiceWorkerRegistrationObjectInfo::New();
  registration_info->registration_id = version_->registration_id();
  registration_info->scope = version_->scope();
  registration_info->update_via_cache =
      blink::mojom::ServiceWorkerUpdateViaCache::kImports;
  mojo::PendingAssociatedRemote<
      blink::mojom::ServiceWorkerRegistrationObjectHost>
      registration_host_remote;
  auto registration_host_receiver =
      registration_host_remote.InitWithNewEndpointAndPassReceiver();
  registration_info->host_remote = std::move(registration_host_remote);
  mojo::PendingAssociatedRemote<blink::mojom::ServiceWorkerRegistrationObject>
      registration_object_remote;
  registration_info->receiver =
      registration_object_remote.InitWithNewEndpointAndPassReceiver();

  // Version object handle for self.serviceWorker.
  auto service_worker_info = blink::mojom::ServiceWorkerObjectInfo::New();
  service_worker_info->version_id = version_->version_id();
  service_worker_info->state = blink::mojom::ServiceWorkerState::kParsed;
  service_worker_info->url = version_->script_url();
  mojo::PendingAssociatedRemote<blink::mojom::ServiceWorkerObjectHost>
      object_host_remote;
  auto object_host_receiver =
      object_host_remote.InitWithNewEndpointAndPassReceiver();
  service_worker_info->host_remote = std::move(object_host_remote);
  mojo::PendingAssociatedRemote<blink::mojom::ServiceWorkerObject>
      service_worker_object_remote;
  service_worker_info->receiver =
      service_worker_object_remote.InitWithNewEndpointAndPassReceiver();

  service_worker_remote_->InitializeGlobalScope(
      std::move(service_worker_host),
      std::move(associated_interfaces_to_browser),
      std::move(associated_interfaces_from_browser_receiver),
      std::move(registration_info), std::move(service_worker_info),
      blink::mojom::FetchHandlerExistence::UNKNOWN,
      blink::mojom::AncestorFrameType::kNormalFrame, version_->key());

  // The sent endpoints associate with the service_worker_ pipe at send time
  // (they were still pending-association), exactly as a cross-process browser
  // would deliver them; mojo then owns the cross-thread teardown of the
  // peers the worker binds. We keep no implementations for these dummy host
  // endpoints (4.10d.3+ wires real ones), so the kept peers simply drop here.
  //
  // Note: we deliberately do NOT call EnableUnassociatedUsage() on the kept
  // peers. That would move the pair onto a dedicated pipe rooted on this
  // (initiator) thread, while the worker binds and destroys its end on the
  // worker thread — tripping the "WeakPtrs must be invalidated on the same
  // sequenced thread" DCHECK when the worker's global scope is torn down on
  // idle (Phase 4.10d.4). Leaving them associated with service_worker_ keeps
  // teardown on the correct sequence.
}

void EmbeddedWorker::OnClientDisconnect() {
  // Renderer side went away unexpectedly. Fail any pending
  // start/stop, reset our pipes, return to STOPPED.
  if (start_callback_) {
    std::move(start_callback_).Run(/*success=*/false);
  }
  if (stop_callback_) {
    std::move(stop_callback_).Run(/*success=*/true);
  }
  client_.reset();
  service_worker_remote_.reset();
  instance_host_receiver_.reset();
  inflight_events_ = 0;
  status_ = Status::STOPPED;
  version_->OnEmbeddedWorkerStopped();
}

// ---- blink::mojom::EmbeddedWorkerInstanceHost --------------------------

void EmbeddedWorker::RequestTermination(RequestTerminationCallback callback) {
  // Idle-timeout teardown: the renderer's idle timer fired (it believes the
  // worker has no inflight events) and is asking permission to stop. Grant
  // it only if we agree there's no inflight work — otherwise an event we
  // just dispatched could be torn down mid-flight. When we grant it, we
  // initiate the stop ourselves (the renderer waits for StopWorker after a
  // true reply); OnStopped follows. When we refuse, the renderer resets its
  // idle timer and keeps running.
  if (status_ != Status::RUNNING) {
    std::move(callback).Run(/*will_be_terminated=*/true);
    return;
  }
  const bool will_be_terminated = inflight_events_ == 0;
  if (will_be_terminated) {
    status_ = Status::STOPPING;
    if (client_) {
      client_->StopWorker();
    }
  }
  std::move(callback).Run(will_be_terminated);
}

void EmbeddedWorker::CountFeature(blink::mojom::WebFeature /*feature*/) {
  // UseCounter telemetry. Liberation does not emit metrics; ignore.
}

void EmbeddedWorker::OnReadyForInspection(
    mojo::PendingRemote<blink::mojom::DevToolsAgent> agent,
    mojo::PendingReceiver<blink::mojom::DevToolsAgentHost> agent_host) {
  // Hand the worker's DevToolsAgent to the DevTools server (Phase 4.12c),
  // which registers a service-worker CDP target. The context routes through a
  // binder injected by RuntimeInit (sibling peer targets must not depend on
  // each other); when DevTools is disabled the binder is unset and the
  // endpoints drop, leaving the worker un-inspected.
  version_->context()->RegisterDevToolsAgent(
      devtools_worker_token_.ToString(), version_->script_url(),
      std::move(agent), std::move(agent_host));
}

void EmbeddedWorker::OnScriptLoaded() {
  // Observed; no host-side action in 4.10d.1.
}

void EmbeddedWorker::OnScriptEvaluationStart() {
  // Observed; the upstream uses this to start a script-evaluation
  // timeout watchdog. Liberation has no timeout enforcement yet.
}

void EmbeddedWorker::OnStarted(
    blink::mojom::ServiceWorkerStartStatus status,
    blink::mojom::ServiceWorkerFetchHandlerType /*fetch_handler_type*/,
    bool /*has_hid_event_handlers*/,
    bool /*has_usb_event_handlers*/,
    int32_t /*thread_id*/,
    blink::mojom::EmbeddedWorkerStartTimingPtr /*start_timing*/) {
  const bool success =
      status == blink::mojom::ServiceWorkerStartStatus::kNormalCompletion;
  status_ = success ? Status::RUNNING : Status::STOPPED;
  if (success) {
    // Arm the idle timer with the default delay so the worker is torn down
    // after it sits idle (the renderer then sends RequestTermination).
    SetIdleDelay(
        base::Seconds(blink::mojom::kServiceWorkerDefaultIdleDelayInSeconds));
  }
  if (start_callback_) {
    std::move(start_callback_).Run(success);
  }
}

void EmbeddedWorker::OnReportException(
    const std::u16string& /*error_message*/,
    int32_t /*line_number*/,
    int32_t /*column_number*/,
    const GURL& /*source_url*/) {
  // Worker exception. 4.10d.1 swallows; future sub-phases will
  // surface via DevTools (4.12).
}

void EmbeddedWorker::OnReportConsoleMessage(
    blink::mojom::ConsoleMessageSource /*source*/,
    blink::mojom::ConsoleMessageLevel /*message_level*/,
    const std::u16string& /*message*/,
    int32_t /*line_number*/,
    const GURL& /*source_url*/) {
  // console.log etc. from the worker. Swallowed for now.
}

void EmbeddedWorker::OnStopped() {
  if (stop_callback_) {
    std::move(stop_callback_).Run(/*success=*/true);
  }
  client_.reset();
  service_worker_remote_.reset();
  instance_host_receiver_.reset();
  inflight_events_ = 0;
  status_ = Status::STOPPED;
  // Let the Version know it's no longer running so it can restart on the
  // next event (RunAfterStartWorker).
  version_->OnEmbeddedWorkerStopped();
}

}  // namespace liberation
