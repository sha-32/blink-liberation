// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/service_worker/service_worker_context_client.h"

#include <utility>

#include "base/check.h"
#include "base/containers/to_vector.h"
#include "base/functional/bind.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "liberation/host/service_worker/embedded_worker_instance_client.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/pending_associated_receiver.h"
#include "mojo/public/cpp/bindings/pending_associated_remote.h"
#include "services/network/public/cpp/wrapper_shared_url_loader_factory.h"
#include "third_party/blink/public/mojom/browser_interface_broker.mojom.h"
#include "third_party/blink/public/mojom/frame/policy_container.mojom.h"
#include "third_party/blink/public/platform/child_url_loader_factory_bundle.h"
#include "third_party/blink/public/platform/web_policy_container.h"
#include "third_party/blink/public/platform/interface_registry.h"
#include "third_party/blink/public/platform/modules/service_worker/web_service_worker_error.h"
#include "third_party/blink/public/platform/modules/service_worker/web_service_worker_fetch_context.h"
#include "third_party/blink/public/platform/url_conversion.h"
#include "third_party/blink/public/platform/url_loader_throttle_provider.h"
#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/public/platform/web_url_response.h"
#include "third_party/blink/public/platform/websocket_handshake_throttle_provider.h"
#include "third_party/blink/public/web/modules/service_worker/web_service_worker_context_proxy.h"
#include "third_party/blink/public/web/web_embedded_worker.h"
#include "third_party/blink/public/web/web_embedded_worker_start_data.h"

namespace liberation {

ServiceWorkerContextClient::ServiceWorkerContextClient(
    const GURL& script_url,
    const blink::RendererPreferences& renderer_preferences,
    mojo::PendingReceiver<blink::mojom::ServiceWorker> service_worker_receiver,
    mojo::PendingReceiver<blink::mojom::ControllerServiceWorker>
        controller_receiver,
    mojo::PendingAssociatedRemote<blink::mojom::EmbeddedWorkerInstanceHost>
        instance_host,
    blink::mojom::ServiceWorkerProviderInfoForStartWorkerPtr provider_info,
    EmbeddedWorkerInstanceClientImpl* owner,
    blink::mojom::EmbeddedWorkerStartTimingPtr start_timing,
    mojo::PendingReceiver<blink::mojom::RendererPreferenceWatcher>
        preference_watcher_receiver,
    std::unique_ptr<blink::PendingURLLoaderFactoryBundle> subresource_loaders,
    mojo::PendingReceiver<blink::mojom::SubresourceLoaderUpdater>
        subresource_loader_updater,
    scoped_refptr<base::SingleThreadTaskRunner> initiator_thread_task_runner,
    const std::vector<std::string>& cors_exempt_header_list,
    const blink::StorageKey& storage_key)
    : script_url_(script_url),
      renderer_preferences_(renderer_preferences),
      preference_watcher_receiver_(std::move(preference_watcher_receiver)),
      initiator_thread_task_runner_(std::move(initiator_thread_task_runner)),
      pending_service_worker_receiver_(std::move(service_worker_receiver)),
      controller_receiver_(std::move(controller_receiver)),
      pending_subresource_loader_updater_(
          std::move(subresource_loader_updater)),
      service_worker_provider_info_(std::move(provider_info)),
      owner_(owner),
      start_timing_(std::move(start_timing)),
      cors_exempt_header_list_(cors_exempt_header_list),
      storage_key_(storage_key) {
  DCHECK(owner_);
  DCHECK(subresource_loaders);
  instance_host_ =
      mojo::SharedAssociatedRemote<blink::mojom::EmbeddedWorkerInstanceHost>(
          std::move(instance_host), initiator_thread_task_runner_);

  // Build the subresource loader bundle. Single-process: there is no
  // out-of-process network service to detect crashes for, so we skip the
  // upstream disconnect-handler dance and just wrap the bundle.
  loader_factories_ = base::MakeRefCounted<blink::ChildURLLoaderFactoryBundle>(
      std::make_unique<blink::ChildPendingURLLoaderFactoryBundle>(
          std::move(subresource_loaders)));
}

ServiceWorkerContextClient::~ServiceWorkerContextClient() {
  // Match upstream: ensure the SharedAssociatedRemote is torn down before
  // the initiator task runner reference drops (crbug.com/1409993).
  instance_host_.reset();
}

void ServiceWorkerContextClient::StartWorkerContextOnInitiatorThread(
    std::unique_ptr<blink::WebEmbeddedWorker> worker,
    std::unique_ptr<blink::WebEmbeddedWorkerStartData> start_data) {
  worker_ = std::move(worker);
  worker_->StartWorkerContext(
      std::move(start_data),
      /*installed_scripts_manager_params=*/nullptr,
      // content_settings: liberation always allows; hand a null remote.
      /*content_settings=*/mojo::NullRemote(),
      // cache_storage: caches.* is out of scope for 4.10 (design doc
      // open question #3); a null remote means "no CacheStorage".
      /*cache_storage=*/mojo::NullRemote(),
      // browser_interface_broker: the worker pulls browser services off
      // this. We hand the one minted in EmbeddedWorker::BuildStartParams.
      std::move(service_worker_provider_info_->browser_interface_broker),
      // No associated-interface registry surfaced to the worker yet.
      blink::InterfaceRegistry::GetEmptyInterfaceRegistry(),
      initiator_thread_task_runner_,
      /*coep_reporting_observer=*/mojo::NullReceiver(),
      /*dip_reporting_observer=*/mojo::NullReceiver());
}

blink::WebEmbeddedWorker& ServiceWorkerContextClient::worker() {
  return *worker_;
}

void ServiceWorkerContextClient::SetWebPolicyContainer(
    blink::WebPolicyContainer* container) {
  web_policy_container_ = container;
}

void ServiceWorkerContextClient::WorkerReadyForInspectionOnInitiatorThread(
    blink::CrossVariantMojoRemote<blink::mojom::DevToolsAgentInterfaceBase>
        devtools_agent_remote,
    blink::CrossVariantMojoReceiver<
        blink::mojom::DevToolsAgentHostInterfaceBase>
        devtools_agent_host_receiver) {
  instance_host_->OnReadyForInspection(
      std::move(devtools_agent_remote), std::move(devtools_agent_host_receiver));
}

void ServiceWorkerContextClient::WorkerScriptLoadedOnWorkerThread() {
  instance_host_->OnScriptLoaded();
}

void ServiceWorkerContextClient::WorkerContextStarted(
    blink::WebServiceWorkerContextProxy* proxy,
    scoped_refptr<base::SequencedTaskRunner> worker_task_runner) {
  worker_task_runner_ = std::move(worker_task_runner);
  proxy_ = proxy;

  // Bind the renderer-side endpoints the browser handed us. Binding the
  // ServiceWorker receiver lets the queued InitializeGlobalScope message
  // (sent by the browser-side EmbeddedWorker) arrive, which unblocks
  // script evaluation.
  DCHECK(pending_service_worker_receiver_.is_valid());
  proxy_->BindServiceWorker(std::move(pending_service_worker_receiver_));

  DCHECK(controller_receiver_.is_valid());
  proxy_->BindControllerServiceWorker(std::move(controller_receiver_));

  // Fill in the policy container's PolicyContainerHost remote here, on the
  // worker thread, so its Connector is rooted on the worker sequence and
  // tears down cleanly when the worker stops (Phase 4.10d.4). We don't
  // service PolicyContainerHost yet, so bind a dedicated remote and drop the
  // receiver — PolicyContainer::UpdateReferrerPolicy's SetReferrerPolicy call
  // then goes nowhere (liberation enforces no policy). The remote only needs
  // to be is_bound(). Mirrors blink's web_embedded_worker_impl_test.cc.
  if (web_policy_container_) {
    mojo::PendingAssociatedRemote<blink::mojom::PolicyContainerHost>
        policy_container_host_remote;
    auto policy_container_host_receiver =
        policy_container_host_remote.InitWithNewEndpointAndPassReceiver();
    policy_container_host_remote.EnableUnassociatedUsage();
    web_policy_container_->remote = std::move(policy_container_host_remote);
    web_policy_container_ = nullptr;
  }
}

void ServiceWorkerContextClient::WillEvaluateScript(
    v8::Local<v8::Context> /*v8_context*/) {
  start_timing_->script_evaluation_start_time = base::TimeTicks::Now();
  instance_host_->OnScriptEvaluationStart();
}

void ServiceWorkerContextClient::DidEvaluateScript(bool success) {
  start_timing_->script_evaluation_end_time = base::TimeTicks::Now();
  SendWorkerStarted(
      success ? blink::mojom::ServiceWorkerStartStatus::kNormalCompletion
              : blink::mojom::ServiceWorkerStartStatus::kAbruptCompletion);
}

void ServiceWorkerContextClient::WillDestroyWorkerContext(
    v8::Local<v8::Context> /*context*/) {
  proxy_ = nullptr;
}

void ServiceWorkerContextClient::WorkerContextDestroyed() {
  instance_host_->OnStopped();

  // base::Unretained is safe: owner_ does not delete itself until this
  // task runs on the initiator thread.
  initiator_thread_task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&EmbeddedWorkerInstanceClientImpl::WorkerContextDestroyed,
                     base::Unretained(owner_)));
}

void ServiceWorkerContextClient::CountFeature(
    blink::mojom::WebFeature feature) {
  instance_host_->CountFeature(feature);
}

void ServiceWorkerContextClient::ReportException(
    const blink::WebString& error_message,
    int line_number,
    int column_number,
    const blink::WebString& source_url) {
  instance_host_->OnReportException(error_message.Utf16(), line_number,
                                    column_number,
                                    blink::WebStringToGURL(source_url));
}

void ServiceWorkerContextClient::ReportConsoleMessage(
    blink::mojom::ConsoleMessageSource source,
    blink::mojom::ConsoleMessageLevel level,
    const blink::WebString& message,
    int line_number,
    const blink::WebString& source_url) {
  instance_host_->OnReportConsoleMessage(source, level, message.Utf16(),
                                         line_number,
                                         blink::WebStringToGURL(source_url));
}

void ServiceWorkerContextClient::RequestTermination(
    RequestTerminationCallback callback) {
  instance_host_->RequestTermination(std::move(callback));
}

scoped_refptr<blink::WebServiceWorkerFetchContext>
ServiceWorkerContextClient::CreateWorkerFetchContextOnInitiatorThread() {
  DCHECK(preference_watcher_receiver_.is_valid());

  // The top-level script is fetched through this factory. It is a remote
  // to the host's URLLoaderFactory (Phase 4.7), wired in
  // EmbeddedWorker::BuildStartParams.
  auto pending_script_loader_factory =
      std::make_unique<network::WrapperPendingSharedURLLoaderFactory>(
          std::move(service_worker_provider_info_->script_loader_factory_remote));

  std::vector<blink::WebString> web_cors_exempt_header_list =
      base::ToVector(cors_exempt_header_list_, &blink::WebString::FromLatin1);

  return blink::WebServiceWorkerFetchContext::Create(
      renderer_preferences_, script_url_, loader_factories_->PassInterface(),
      std::move(pending_script_loader_factory),
      /*script_url_to_skip_throttling=*/blink::WebURL(),
      /*throttle_provider=*/nullptr,
      /*websocket_handshake_throttle_provider=*/nullptr,
      std::move(preference_watcher_receiver_),
      std::move(pending_subresource_loader_updater_),
      web_cors_exempt_header_list, storage_key_.IsThirdPartyContext());
}

void ServiceWorkerContextClient::OnNavigationPreloadResponse(
    int /*fetch_event_id*/,
    std::unique_ptr<blink::WebURLResponse> /*response*/,
    mojo::ScopedDataPipeConsumerHandle /*data_pipe*/) {
  // Navigation preload is out of scope for 4.10d.
}

void ServiceWorkerContextClient::OnNavigationPreloadComplete(
    int /*fetch_event_id*/,
    base::TimeTicks /*completion_time*/,
    int64_t /*encoded_data_length*/,
    int64_t /*encoded_body_length*/,
    int64_t /*decoded_body_length*/) {}

void ServiceWorkerContextClient::OnNavigationPreloadError(
    int /*fetch_event_id*/,
    std::unique_ptr<blink::WebServiceWorkerError> /*error*/) {}

void ServiceWorkerContextClient::SendWorkerStarted(
    blink::mojom::ServiceWorkerStartStatus status) {
  DCHECK(proxy_);
  instance_host_->OnStarted(status, proxy_->FetchHandlerType(),
                            proxy_->HasHidEventHandlers(),
                            proxy_->HasUsbEventHandlers(),
                            /*thread_id=*/0, std::move(start_timing_));
}

}  // namespace liberation
