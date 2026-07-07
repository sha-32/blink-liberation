// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/service_worker/service_worker_object_host.h"

#include <utility>

#include "third_party/blink/public/mojom/messaging/transferable_message.mojom.h"

namespace liberation {

ServiceWorkerObjectHost::ServiceWorkerObjectHost(
    scoped_refptr<ServiceWorkerVersion> version)
    : version_(std::move(version)) {
  version_->AddListener(this);
}

ServiceWorkerObjectHost::~ServiceWorkerObjectHost() {
  version_->RemoveListener(this);
}

blink::mojom::ServiceWorkerObjectInfoPtr
ServiceWorkerObjectHost::CreateCompleteObjectInfoToSend() {
  auto info = blink::mojom::ServiceWorkerObjectInfo::New();
  info->version_id = version_->version_id();
  info->state = version_->BlinkState();
  info->url = version_->script_url();
  receivers_.Add(this, info->host_remote.InitWithNewEndpointAndPassReceiver());

  remote_object_.reset();
  info->receiver = remote_object_.BindNewEndpointAndPassReceiver();
  return info;
}

void ServiceWorkerObjectHost::OnVersionStateChanged(
    ServiceWorkerVersion* version) {
  if (remote_object_) {
    remote_object_->StateChanged(version->BlinkState());
  }
}

void ServiceWorkerObjectHost::PostMessageToServiceWorker(
    blink::TransferableMessage /*message*/) {
  // No running worker in 4.10c — drop. 4.10d will route this into
  // ServiceWorkerGlobalScope's message event.
}

void ServiceWorkerObjectHost::TerminateForTesting(
    TerminateForTestingCallback callback) {
  // Test hook. We have nothing to terminate; respond so the caller's
  // await doesn't hang.
  std::move(callback).Run();
}

}  // namespace liberation
