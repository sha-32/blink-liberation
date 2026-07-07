// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/service_worker/embedded_worker_instance_client.h"

#include <utility>

#include "base/check.h"
#include "base/functional/bind.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "liberation/host/service_worker/service_worker_context_client.h"
#include "third_party/blink/public/platform/web_fetch_client_settings_object.h"
#include "third_party/blink/public/platform/web_policy_container.h"
#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/public/web/web_embedded_worker.h"
#include "third_party/blink/public/web/web_embedded_worker_start_data.h"

namespace liberation {

// static
void EmbeddedWorkerInstanceClientImpl::BindReceiver(
    mojo::PendingReceiver<blink::mojom::EmbeddedWorkerInstanceClient>
        receiver) {
  // Self-owned; see class documentation. Captures the current (initiator)
  // thread's task runner.
  new EmbeddedWorkerInstanceClientImpl(
      std::move(receiver),
      base::SingleThreadTaskRunner::GetCurrentDefault());
}

EmbeddedWorkerInstanceClientImpl::EmbeddedWorkerInstanceClientImpl(
    mojo::PendingReceiver<blink::mojom::EmbeddedWorkerInstanceClient> receiver,
    scoped_refptr<base::SingleThreadTaskRunner> initiator_thread_task_runner)
    : receiver_(this, std::move(receiver)),
      initiator_thread_task_runner_(std::move(initiator_thread_task_runner)) {
  receiver_.set_disconnect_handler(base::BindOnce(
      &EmbeddedWorkerInstanceClientImpl::OnError, base::Unretained(this)));
}

EmbeddedWorkerInstanceClientImpl::~EmbeddedWorkerInstanceClientImpl() = default;

void EmbeddedWorkerInstanceClientImpl::WorkerContextDestroyed() {
  delete this;
}

void EmbeddedWorkerInstanceClientImpl::StartWorker(
    blink::mojom::EmbeddedWorkerStartParamsPtr params) {
  DCHECK(!service_worker_context_client_);

  auto start_timing = blink::mojom::EmbeddedWorkerStartTiming::New();
  start_timing->start_worker_received_time = base::TimeTicks::Now();

  std::unique_ptr<blink::WebEmbeddedWorkerStartData> start_data =
      BuildStartData(*params);
  // We always start fresh (uninstalled) workers in v1, so there is no
  // browser-provided main_script_load_params; the worker fetches its
  // top-level script through the script loader factory.
  //
  // The policy container needs a *bound* PolicyContainerHost remote by the
  // time the worker reads it (ServiceWorkerGlobalScope::Initialize ->
  // PolicyContainer::UpdateReferrerPolicy DCHECKs is_bound()). Critically,
  // that remote must be bound on the *worker* thread, where the
  // PolicyContainer is later destroyed — binding it here on the initiator
  // thread roots its Connector on the wrong sequence and crashes when the
  // worker is torn down on idle (Phase 4.10d.4). So we hand the empty
  // container to ServiceWorkerContextClient, which binds the remote on the
  // worker thread in WorkerContextStarted. Mirrors the blink test's
  // MockServiceWorkerContextClient::WorkerContextStarted.
  start_data->policy_container = std::make_unique<blink::WebPolicyContainer>();
  start_data->is_cross_origin_isolated = params->cross_origin_isolated;

  service_worker_context_client_ = std::make_unique<ServiceWorkerContextClient>(
      params->script_url, params->renderer_preferences,
      std::move(params->service_worker_receiver),
      std::move(params->controller_receiver), std::move(params->instance_host),
      std::move(params->provider_info), this, std::move(start_timing),
      std::move(params->preference_watcher_receiver),
      std::move(params->subresource_loader_factories),
      std::move(params->subresource_loader_updater),
      initiator_thread_task_runner_, params->cors_exempt_header_list,
      params->storage_key);

  // The WebPolicyContainer outlives this call (it's owned by start_data,
  // which the worker consumes on its own thread). The context client fills
  // in its PolicyContainerHost remote on the worker thread.
  service_worker_context_client_->SetWebPolicyContainer(
      start_data->policy_container.get());

  auto worker =
      blink::WebEmbeddedWorker::Create(service_worker_context_client_.get());
  service_worker_context_client_->StartWorkerContextOnInitiatorThread(
      std::move(worker), std::move(start_data));
}

void EmbeddedWorkerInstanceClientImpl::StopWorker() {
  // StopWorker must come after StartWorker. Tell the worker thread to stop;
  // we finish in WorkerContextDestroyed() once it has.
  DCHECK(service_worker_context_client_);
  service_worker_context_client_->worker().TerminateWorkerContext();
}

void EmbeddedWorkerInstanceClientImpl::OnError() {
  // The browser-side EmbeddedWorker dropped its remote.
  if (service_worker_context_client_) {
    // Worker is running: stop it, then finish in WorkerContextDestroyed().
    StopWorker();
    return;
  }
  delete this;
}

std::unique_ptr<blink::WebEmbeddedWorkerStartData>
EmbeddedWorkerInstanceClientImpl::BuildStartData(
    const blink::mojom::EmbeddedWorkerStartParams& params) {
  // The browser always sends a non-null outside_fetch_client_settings_object
  // with a null policy_container_policies (see EmbeddedWorker::
  // BuildStartParams), so an empty WebPolicyContainerPolicies is the
  // faithful translation. ToWebPolicyContainerPolicies() lives in
  // blink-internal code we can't reach from the public API.
  auto start_data = std::make_unique<blink::WebEmbeddedWorkerStartData>(
      blink::WebFetchClientSettingsObject(
          blink::WebPolicyContainerPolicies(),
          params.outside_fetch_client_settings_object->outgoing_referrer,
          params.outside_fetch_client_settings_object
              ->insecure_requests_policy));

  start_data->script_url = params.script_url;
  start_data->user_agent = blink::WebString::FromUtf8(params.user_agent);
  start_data->ua_metadata = params.ua_metadata;
  start_data->script_type = params.script_type;
  start_data->wait_for_debugger_mode =
      params.wait_for_debugger
          ? blink::WebEmbeddedWorkerStartData::kWaitForDebugger
          : blink::WebEmbeddedWorkerStartData::kDontWaitForDebugger;
  start_data->devtools_worker_token = params.devtools_worker_token;
  start_data->service_worker_token = params.service_worker_token;
  start_data->ukm_source_id = params.ukm_source_id;
  return start_data;
}

}  // namespace liberation
