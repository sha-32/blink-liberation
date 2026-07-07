// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_CONTEXT_CLIENT_H_
#define LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_CONTEXT_CLIENT_H_

#include <stdint.h>

#include <memory>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "mojo/public/cpp/bindings/pending_associated_remote.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/shared_associated_remote.h"
#include "third_party/blink/public/common/renderer_preferences/renderer_preferences.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/mojom/renderer_preference_watcher.mojom.h"
#include "third_party/blink/public/mojom/service_worker/controller_service_worker.mojom.h"
#include "third_party/blink/public/mojom/service_worker/embedded_worker.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_provider.mojom.h"
#include "third_party/blink/public/mojom/worker/subresource_loader_updater.mojom.h"
#include "third_party/blink/public/web/modules/service_worker/web_service_worker_context_client.h"
#include "url/gurl.h"

namespace base {
class SequencedTaskRunner;
class SingleThreadTaskRunner;
}  // namespace base

namespace blink {
class ChildURLLoaderFactoryBundle;
class PendingURLLoaderFactoryBundle;
class WebEmbeddedWorker;
struct WebEmbeddedWorkerStartData;
struct WebPolicyContainer;
class WebServiceWorkerContextProxy;
}  // namespace blink

namespace liberation {

class EmbeddedWorkerInstanceClientImpl;

// Renderer-side glue between Blink's ServiceWorkerGlobalScope and the
// liberation host. This is the in-process counterpart to the browser-side
// EmbeddedWorker: it implements blink::WebServiceWorkerContextClient,
// owns the blink::WebEmbeddedWorker that runs the actual JS context, and
// translates Blink's startup callbacks into the
// blink.mojom.EmbeddedWorkerInstanceHost messages the browser side
// observes (OnReadyForInspection / OnScriptLoaded /
// OnScriptEvaluationStart / OnStarted / OnStopped).
//
// Heritage: this is a stripped-down rewrite of upstream
// //content/renderer/service_worker/service_worker_context_client.cc
// (deleted in Phase 3). Everything that talked to the content layer
// (GetContentClient()->renderer(), BlinkInterfaceRegistryImpl,
// out-of-process network-service crash detection) is removed; what
// remains is the worker-startup state machine and subresource/script
// loader plumbing.
//
// Threading mirrors upstream: the object is created and destroyed on the
// "initiator thread" (the engine main thread in liberation). Blink
// invokes WorkerContextStarted / WillEvaluateScript / DidEvaluateScript /
// WorkerScriptLoadedOnWorkerThread / WorkerContextDestroyed on the worker
// thread; CreateWorkerFetchContextOnInitiatorThread and
// WorkerReadyForInspectionOnInitiatorThread run on the initiator thread.
// instance_host_ is a SharedAssociatedRemote, so calls from either thread
// are safely posted to the initiator sequence.
//
// Lifetime: owned by EmbeddedWorkerInstanceClientImpl. WebEmbeddedWorker
// is owned here (worker_). On stop, Blink calls WorkerContextDestroyed on
// the worker thread, which posts back to the owner on the initiator
// thread to delete the owner (and transitively this).
class ServiceWorkerContextClient : public blink::WebServiceWorkerContextClient {
 public:
  ServiceWorkerContextClient(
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
      const blink::StorageKey& storage_key);

  ServiceWorkerContextClient(const ServiceWorkerContextClient&) = delete;
  ServiceWorkerContextClient& operator=(const ServiceWorkerContextClient&) =
      delete;

  ~ServiceWorkerContextClient() override;

  // Called on the initiator thread. Hands the worker over and starts its
  // execution context.
  void StartWorkerContextOnInitiatorThread(
      std::unique_ptr<blink::WebEmbeddedWorker> worker,
      std::unique_ptr<blink::WebEmbeddedWorkerStartData> start_data);

  // Called on the initiator thread before StartWorkerContextOnInitiatorThread.
  // `container` is owned by the start data; WorkerContextStarted (worker
  // thread) fills in its PolicyContainerHost remote so the remote's Connector
  // is rooted on the worker sequence (see embedded_worker_instance_client.cc).
  void SetWebPolicyContainer(blink::WebPolicyContainer* container);

  // Called on the initiator thread.
  blink::WebEmbeddedWorker& worker();

  // blink::WebServiceWorkerContextClient:
  void WorkerReadyForInspectionOnInitiatorThread(
      blink::CrossVariantMojoRemote<blink::mojom::DevToolsAgentInterfaceBase>
          devtools_agent_remote,
      blink::CrossVariantMojoReceiver<
          blink::mojom::DevToolsAgentHostInterfaceBase>
          devtools_agent_host_receiver) override;
  void WorkerScriptLoadedOnWorkerThread() override;
  void WorkerContextStarted(
      blink::WebServiceWorkerContextProxy* proxy,
      scoped_refptr<base::SequencedTaskRunner> worker_task_runner) override;
  void WillEvaluateScript(v8::Local<v8::Context> v8_context) override;
  void DidEvaluateScript(bool success) override;
  void WillDestroyWorkerContext(v8::Local<v8::Context> context) override;
  void WorkerContextDestroyed() override;
  void CountFeature(blink::mojom::WebFeature feature) override;
  void ReportException(const blink::WebString& error_message,
                       int line_number,
                       int column_number,
                       const blink::WebString& source_url) override;
  void ReportConsoleMessage(blink::mojom::ConsoleMessageSource source,
                            blink::mojom::ConsoleMessageLevel level,
                            const blink::WebString& message,
                            int line_number,
                            const blink::WebString& source_url) override;
  void RequestTermination(RequestTerminationCallback callback) override;
  scoped_refptr<blink::WebServiceWorkerFetchContext>
  CreateWorkerFetchContextOnInitiatorThread() override;
  void OnNavigationPreloadResponse(
      int fetch_event_id,
      std::unique_ptr<blink::WebURLResponse> response,
      mojo::ScopedDataPipeConsumerHandle data_pipe) override;
  void OnNavigationPreloadComplete(int fetch_event_id,
                                   base::TimeTicks completion_time,
                                   int64_t encoded_data_length,
                                   int64_t encoded_body_length,
                                   int64_t decoded_body_length) override;
  void OnNavigationPreloadError(
      int fetch_event_id,
      std::unique_ptr<blink::WebServiceWorkerError> error) override;

 private:
  // Sends the OnStarted message to the browser side. Runs on the worker
  // thread (from DidEvaluateScript).
  void SendWorkerStarted(blink::mojom::ServiceWorkerStartStatus status);

  const GURL script_url_;

  blink::RendererPreferences renderer_preferences_;
  // Consumed by CreateWorkerFetchContextOnInitiatorThread.
  mojo::PendingReceiver<blink::mojom::RendererPreferenceWatcher>
      preference_watcher_receiver_;

  scoped_refptr<base::SingleThreadTaskRunner> initiator_thread_task_runner_;
  scoped_refptr<base::SequencedTaskRunner> worker_task_runner_;

  // Valid between WorkerContextStarted and WillDestroyWorkerContext.
  raw_ptr<blink::WebServiceWorkerContextProxy> proxy_ = nullptr;

  // Bound to the worker on the worker thread in WorkerContextStarted.
  mojo::PendingReceiver<blink::mojom::ServiceWorker>
      pending_service_worker_receiver_;
  mojo::PendingReceiver<blink::mojom::ControllerServiceWorker>
      controller_receiver_;
  mojo::PendingReceiver<blink::mojom::SubresourceLoaderUpdater>
      pending_subresource_loader_updater_;

  // Bound on the initiator thread; thread-safe (posts to initiator).
  mojo::SharedAssociatedRemote<blink::mojom::EmbeddedWorkerInstanceHost>
      instance_host_;

  // Holds the container-host keep-alive remote plus the
  // script_loader_factory_remote used for the top-level script fetch.
  blink::mojom::ServiceWorkerProviderInfoForStartWorkerPtr
      service_worker_provider_info_;

  // Owns this; outlives this. Notified on the initiator thread when the
  // worker context is torn down.
  raw_ptr<EmbeddedWorkerInstanceClientImpl> owner_;

  blink::mojom::EmbeddedWorkerStartTimingPtr start_timing_;

  // Subresource loader bundle, built from the start params.
  scoped_refptr<blink::ChildURLLoaderFactoryBundle> loader_factories_;

  std::unique_ptr<blink::WebEmbeddedWorker> worker_;

  std::vector<std::string> cors_exempt_header_list_;
  blink::StorageKey storage_key_;

  // Owned by the start data; valid until the worker consumes it. We fill its
  // PolicyContainerHost remote on the worker thread in WorkerContextStarted,
  // then clear this pointer.
  raw_ptr<blink::WebPolicyContainer> web_policy_container_ = nullptr;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_CONTEXT_CLIENT_H_
