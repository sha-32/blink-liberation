// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SERVICE_WORKER_EMBEDDED_WORKER_INSTANCE_CLIENT_H_
#define LIBERATION_HOST_SERVICE_WORKER_EMBEDDED_WORKER_INSTANCE_CLIENT_H_

#include <memory>
#include <string>
#include <vector>

#include "base/memory/scoped_refptr.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "third_party/blink/public/mojom/service_worker/embedded_worker.mojom.h"

namespace base {
class SingleThreadTaskRunner;
}

namespace blink {
struct WebEmbeddedWorkerStartData;
}

namespace liberation {

class ServiceWorkerContextClient;

// Renderer-side endpoint that boots a real Blink service-worker JS
// context. The browser-side EmbeddedWorker binds an
// EmbeddedWorkerInstanceClient remote and sends StartWorker; this class
// receives it, constructs a ServiceWorkerContextClient + a
// blink::WebEmbeddedWorker, and starts the worker execution context.
//
// This is a stripped-down rewrite of upstream
// //content/renderer/service_worker/embedded_worker_instance_client_impl
// (deleted in Phase 3 along with all of //content/renderer). 4.10d.1
// shipped a StubEmbeddedWorkerInstanceClient that only synthesized the
// startup callback chain; 4.10d.2 replaces it with this real impl, which
// actually evaluates the worker script in V8.
//
// Lifetime: this object owns itself. It is created with `new` (not a
// SelfOwnedReceiver) because, when the worker is running, it must give
// the worker thread a chance to stop — via TerminateWorkerContext() —
// and wait for WorkerContextDestroyed() before deleting itself. The
// instance lives on, and all its methods run on, the initiator thread
// (the engine main thread in single-process liberation).
class EmbeddedWorkerInstanceClientImpl
    : public blink::mojom::EmbeddedWorkerInstanceClient {
 public:
  // Creates a self-owned instance bound to `receiver`, capturing the
  // current (initiator) thread's task runner. Same entry-point name the
  // 4.10d.1 stub used, so ServiceWorkerContext's binder is unchanged.
  static void BindReceiver(
      mojo::PendingReceiver<blink::mojom::EmbeddedWorkerInstanceClient>
          receiver);

  EmbeddedWorkerInstanceClientImpl(const EmbeddedWorkerInstanceClientImpl&) =
      delete;
  EmbeddedWorkerInstanceClientImpl& operator=(
      const EmbeddedWorkerInstanceClientImpl&) = delete;

  ~EmbeddedWorkerInstanceClientImpl() override;

  // Destroys `this`. Called from ServiceWorkerContextClient on the
  // initiator thread once the worker thread has fully stopped.
  void WorkerContextDestroyed();

  // blink::mojom::EmbeddedWorkerInstanceClient:
  void StopWorker() override;

 private:
  EmbeddedWorkerInstanceClientImpl(
      mojo::PendingReceiver<blink::mojom::EmbeddedWorkerInstanceClient>
          receiver,
      scoped_refptr<base::SingleThreadTaskRunner> initiator_thread_task_runner);

  // blink::mojom::EmbeddedWorkerInstanceClient:
  void StartWorker(blink::mojom::EmbeddedWorkerStartParamsPtr params) override;

  // Mojo disconnect handler for `receiver_`.
  void OnError();

  std::unique_ptr<blink::WebEmbeddedWorkerStartData> BuildStartData(
      const blink::mojom::EmbeddedWorkerStartParams& params);

  mojo::Receiver<blink::mojom::EmbeddedWorkerInstanceClient> receiver_;

  scoped_refptr<base::SingleThreadTaskRunner> initiator_thread_task_runner_;

  // nullptr means the worker is not running.
  std::unique_ptr<ServiceWorkerContextClient> service_worker_context_client_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SERVICE_WORKER_EMBEDDED_WORKER_INSTANCE_CLIENT_H_
