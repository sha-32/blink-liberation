// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/service_worker/service_worker_version.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/task/sequenced_task_runner.h"
#include "liberation/host/service_worker/embedded_worker.h"
#include "liberation/host/service_worker/service_worker_context.h"
#include "third_party/blink/public/mojom/service_worker/dispatch_fetch_event_params.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_fetch_response_callback.mojom.h"

namespace liberation {

ServiceWorkerVersion::ServiceWorkerVersion(int64_t version_id,
                                           int64_t registration_id,
                                           const GURL& script_url,
                                           const GURL& scope,
                                           const blink::StorageKey& key,
                                           ServiceWorkerContext* context)
    : version_id_(version_id),
      registration_id_(registration_id),
      script_url_(script_url),
      scope_(scope),
      key_(key),
      context_(context) {}

ServiceWorkerVersion::~ServiceWorkerVersion() = default;

blink::mojom::ServiceWorkerState ServiceWorkerVersion::BlinkState() const {
  switch (status_) {
    case Status::NEW:
      return blink::mojom::ServiceWorkerState::kParsed;
    case Status::INSTALLING:
      return blink::mojom::ServiceWorkerState::kInstalling;
    case Status::INSTALLED:
      return blink::mojom::ServiceWorkerState::kInstalled;
    case Status::ACTIVATING:
      return blink::mojom::ServiceWorkerState::kActivating;
    case Status::ACTIVATED:
      return blink::mojom::ServiceWorkerState::kActivated;
    case Status::REDUNDANT:
      return blink::mojom::ServiceWorkerState::kRedundant;
  }
}

void ServiceWorkerVersion::SetStatus(Status status) {
  if (status_ == status) {
    return;
  }
  status_ = status;
  for (auto& listener : listeners_) {
    listener.OnVersionStateChanged(this);
  }
}

void ServiceWorkerVersion::AddListener(Listener* listener) {
  listeners_.AddObserver(listener);
}

void ServiceWorkerVersion::RemoveListener(Listener* listener) {
  listeners_.RemoveObserver(listener);
}

void ServiceWorkerVersion::StartWorker(StatusCallback callback) {
  // 4.10d.2: route through an EmbeddedWorker that boots a real Blink
  // WebEmbeddedWorker via the renderer-side
  // EmbeddedWorkerInstanceClientImpl. `callback` fires once the worker
  // has fetched and evaluated its top-level script in V8 (OnStarted),
  // or false if startup failed / the client disconnected.
  if (!embedded_worker_) {
    embedded_worker_ = std::make_unique<EmbeddedWorker>(this);
  }
  auto client_receiver =
      embedded_worker_->Start(base::BindOnce(
          &ServiceWorkerVersion::OnEmbeddedWorkerStarted,
          // Version is refcounted; this->RetainedRef keeps us alive
          // until the callback fires (Mojo guarantees it does, even
          // if the renderer disconnects, via OnClientDisconnect).
          base::RetainedRef(this), std::move(callback)));
  context_->BindEmbeddedWorkerInstanceClient(std::move(client_receiver));
}

void ServiceWorkerVersion::OnEmbeddedWorkerStarted(StatusCallback callback,
                                                   bool success) {
  std::move(callback).Run(success);
}

bool ServiceWorkerVersion::IsRunning() const {
  return embedded_worker_ &&
         embedded_worker_->status() == EmbeddedWorker::Status::RUNNING;
}

void ServiceWorkerVersion::SetIdleDelay(base::TimeDelta delay) {
  if (embedded_worker_) {
    embedded_worker_->SetIdleDelay(delay);
  }
}

void ServiceWorkerVersion::RunAfterStartWorker(StatusCallback callback) {
  if (IsRunning()) {
    std::move(callback).Run(/*success=*/true);
    return;
  }
  pending_start_callbacks_.push_back(std::move(callback));
  // A start is already in flight, or the worker is mid-teardown (we'll
  // restart from OnEmbeddedWorkerStopped). Either way, don't start twice.
  if (starting_) {
    return;
  }
  if (embedded_worker_ &&
      embedded_worker_->status() == EmbeddedWorker::Status::STOPPING) {
    return;
  }
  StartWorkerForPendingCallbacks();
}

void ServiceWorkerVersion::StartWorkerForPendingCallbacks() {
  starting_ = true;
  StartWorker(base::BindOnce(
      &ServiceWorkerVersion::FlushPendingStartCallbacks, base::RetainedRef(this)));
}

void ServiceWorkerVersion::FlushPendingStartCallbacks(bool success) {
  starting_ = false;
  std::vector<StatusCallback> callbacks = std::move(pending_start_callbacks_);
  pending_start_callbacks_.clear();
  for (auto& callback : callbacks) {
    std::move(callback).Run(success);
  }
}

void ServiceWorkerVersion::DispatchFetchEvent(
    blink::mojom::DispatchFetchEventParamsPtr params,
    mojo::PendingRemote<blink::mojom::ServiceWorkerFetchResponseCallback>
        response_callback,
    base::OnceCallback<void(blink::mojom::ServiceWorkerEventStatus)> finished) {
  RunAfterStartWorker(base::BindOnce(
      [](scoped_refptr<ServiceWorkerVersion> self,
         blink::mojom::DispatchFetchEventParamsPtr params,
         mojo::PendingRemote<blink::mojom::ServiceWorkerFetchResponseCallback>
             response_callback,
         base::OnceCallback<void(blink::mojom::ServiceWorkerEventStatus)>
             finished,
         bool started) {
        if (!started) {
          std::move(finished).Run(
              blink::mojom::ServiceWorkerEventStatus::ABORTED);
          return;
        }
        self->embedded_worker_->DispatchFetchEventForMainResource(
            std::move(params), std::move(response_callback),
            std::move(finished));
      },
      base::WrapRefCounted(this), std::move(params),
      std::move(response_callback), std::move(finished)));
}

void ServiceWorkerVersion::OnEmbeddedWorkerStopped() {
  if (stopped_closure_for_testing_) {
    std::move(stopped_closure_for_testing_).Run();
  }
  // If events were requested while the worker was tearing down, boot a fresh
  // one now to drain them.
  if (!pending_start_callbacks_.empty() && !starting_) {
    StartWorkerForPendingCallbacks();
  }
}

void ServiceWorkerVersion::RunInstallEvent(StatusCallback callback) {
  // 4.10d.3/4: ensure the worker is running (restart it if it idled out),
  // then dispatch a real install event. The callback fires after the
  // handler runs and any event.waitUntil() promise settles.
  RunAfterStartWorker(base::BindOnce(
      [](scoped_refptr<ServiceWorkerVersion> self, StatusCallback callback,
         bool started) {
        if (!started) {
          std::move(callback).Run(/*success=*/false);
          return;
        }
        self->embedded_worker_->DispatchInstallEvent(std::move(callback));
      },
      base::WrapRefCounted(this), std::move(callback)));
}

void ServiceWorkerVersion::RunActivateEvent(StatusCallback callback) {
  RunAfterStartWorker(base::BindOnce(
      [](scoped_refptr<ServiceWorkerVersion> self, StatusCallback callback,
         bool started) {
        if (!started) {
          std::move(callback).Run(/*success=*/false);
          return;
        }
        self->embedded_worker_->DispatchActivateEvent(std::move(callback));
      },
      base::WrapRefCounted(this), std::move(callback)));
}

}  // namespace liberation
