// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_OBJECT_HOST_H_
#define LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_OBJECT_HOST_H_

#include "base/memory/scoped_refptr.h"
#include "liberation/host/service_worker/service_worker_version.h"
#include "mojo/public/cpp/bindings/associated_receiver_set.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_object.mojom.h"

namespace liberation {

// In-process impl of blink.mojom.ServiceWorkerObjectHost. One ObjectHost
// per (ContainerHost, Version) — the ContainerHost's version object
// manager owns it. Holds a strong ref on the Version so it outlives
// every renderer-side handle pointing at this version.
//
// Phase 4.10c (skeleton): CreateCompleteObjectInfoToSend() is real;
// PostMessageToServiceWorker and TerminateForTesting are stubbed.
// PostMessage requires a running worker thread to deliver into —
// arrives in 4.10d once EmbeddedWorker is up. TerminateForTesting is
// upstream's test hook and v1 has no use for it.
//
// Subscribes to Version::Listener to forward state transitions onto
// the renderer-side ServiceWorkerObject via |remote_object_|. Each
// transition calls `remote_object_->StateChanged(version->BlinkState())`.
class ServiceWorkerObjectHost : public blink::mojom::ServiceWorkerObjectHost,
                                public ServiceWorkerVersion::Listener {
 public:
  explicit ServiceWorkerObjectHost(scoped_refptr<ServiceWorkerVersion> version);

  ServiceWorkerObjectHost(const ServiceWorkerObjectHost&) = delete;
  ServiceWorkerObjectHost& operator=(const ServiceWorkerObjectHost&) = delete;

  ~ServiceWorkerObjectHost() override;

  // Builds a ServiceWorkerObjectInfo for sending across the wire. Each
  // call rebinds the renderer-side AssociatedRemote, matching upstream
  // (one live remote per renderer view of this version).
  blink::mojom::ServiceWorkerObjectInfoPtr CreateCompleteObjectInfoToSend();

  ServiceWorkerVersion* version() { return version_.get(); }

 private:
  // ServiceWorkerVersion::Listener.
  void OnVersionStateChanged(ServiceWorkerVersion* version) override;

  // blink::mojom::ServiceWorkerObjectHost.
  void PostMessageToServiceWorker(
      blink::TransferableMessage message) override;
  void TerminateForTesting(TerminateForTestingCallback callback) override;

  const scoped_refptr<ServiceWorkerVersion> version_;

  mojo::AssociatedReceiverSet<blink::mojom::ServiceWorkerObjectHost> receivers_;
  mojo::AssociatedRemote<blink::mojom::ServiceWorkerObject> remote_object_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SERVICE_WORKER_SERVICE_WORKER_OBJECT_HOST_H_
