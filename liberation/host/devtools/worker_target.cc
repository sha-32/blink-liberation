// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/devtools/worker_target.h"

#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "liberation/host/devtools/cdp_session.h"
#include "liberation/host/devtools/devtools_session_host.h"
#include "third_party/inspector_protocol/crdtp/json.h"
#include "third_party/inspector_protocol/crdtp/span.h"
#include "third_party/inspector_protocol/crdtp/status.h"

namespace liberation {

WorkerTarget::WorkerTarget(
    std::string id,
    GURL url,
    mojo::PendingRemote<blink::mojom::DevToolsAgent> agent,
    mojo::PendingReceiver<blink::mojom::DevToolsAgentHost> agent_host)
    : id_(std::move(id)), url_(std::move(url)), agent_(std::move(agent)) {
  // When the worker stops (e.g. idle termination), the agent pipe drops; tear
  // down any attached session bridge. v1 leaves the (now-stale) target in the
  // registry — re-attaching to a stopped worker fails gracefully rather than
  // restarting it (a v2 concern; see the design doc).
  agent_.set_disconnect_handler(base::BindOnce(
      &WorkerTarget::OnAgentDisconnected, base::Unretained(this)));
  if (agent_host.is_valid()) {
    agent_host_receiver_.Bind(std::move(agent_host));
  }
}

void WorkerTarget::OnAgentDisconnected() {
  session_host_.reset();
}

WorkerTarget::~WorkerTarget() = default;

std::string WorkerTarget::id() const {
  return id_;
}

std::string WorkerTarget::type() const {
  return "service_worker";
}

std::string WorkerTarget::title() const {
  return url_.spec();
}

std::string WorkerTarget::url() const {
  return url_.spec();
}

void WorkerTarget::AttachClient(CdpSession* session) {
  // v1 supports a single attached client; a new attach replaces any prior.
  session_host_ = std::make_unique<DevToolsSessionHost>(session);
  session_host_->AttachTo(agent_.get());
}

void WorkerTarget::DetachClient(CdpSession* /*session*/) {
  session_host_.reset();
}

bool WorkerTarget::DispatchCommand(CdpSession* session,
                                   int call_id,
                                   const std::string& method,
                                   const base::DictValue* /*params*/,
                                   const std::string& raw_message) {
  if (!session_host_) {
    session->SendError(call_id, -32603, "No DevTools session attached");
    return true;
  }
  // Blink's DevToolsSession requires CBOR-encoded commands (it DCHECKs
  // IsCBORMessage); the client speaks JSON, so transcode here. Responses come
  // back as JSON because we attached with client_expects_binary_responses=false.
  std::vector<uint8_t> cbor;
  crdtp::Status status =
      crdtp::json::ConvertJSONToCBOR(crdtp::SpanFrom(raw_message), &cbor);
  if (!status.ok()) {
    session->SendError(call_id, -32700,
                       "Failed to transcode command to CBOR");
    return true;
  }
  session_host_->DispatchCommand(call_id, method, cbor);
  return true;
}

void WorkerTarget::ChildTargetCreated(
    mojo::PendingRemote<blink::mojom::DevToolsAgent> /*worker_devtools_agent*/,
    mojo::PendingReceiver<blink::mojom::DevToolsAgentHost>
    /*worker_devtools_agent_host*/,
    const GURL& /*url*/,
    const std::string& /*name*/,
    const base::UnguessableToken& /*devtools_worker_token*/,
    bool /*waiting_for_debugger*/,
    blink::mojom::DevToolsExecutionContextType /*context_type*/) {
  // Nested workers/worklets are not surfaced as targets in v1; drop.
}

void WorkerTarget::MainThreadDebuggerPaused() {}
void WorkerTarget::MainThreadDebuggerResumed() {}
void WorkerTarget::BringToForeground() {}

}  // namespace liberation
