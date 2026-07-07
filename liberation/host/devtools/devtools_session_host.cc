// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/devtools/devtools_session_host.h"

#include <string>
#include <utility>

#include "liberation/host/devtools/cdp_session.h"

namespace liberation {

DevToolsSessionHost::DevToolsSessionHost(CdpSession* client)
    : client_(client) {}

DevToolsSessionHost::~DevToolsSessionHost() = default;

void DevToolsSessionHost::AttachTo(blink::mojom::DevToolsAgent* agent) {
  // Mirrors content::DevToolsSession::AttachToAgent. The associated host /
  // session endpoints associate with the agent's pipe as they ride this call;
  // io_session is a plain pipe. No reattach state in the single-process host.
  agent->AttachDevToolsSession(
      receiver_.BindNewEndpointAndPassRemote(),
      session_.BindNewEndpointAndPassReceiver(),
      io_session_.BindNewPipeAndPassReceiver(),
      /*reattach_session_state=*/nullptr,
      /*script_to_evaluate_on_load=*/std::string(),
      /*client_expects_binary_responses=*/false,
      /*client_is_trusted=*/true,
      /*session_id=*/std::string(),
      /*session_waits_for_debugger=*/false);
}

void DevToolsSessionHost::DispatchCommand(int call_id,
                                          const std::string& method,
                                          base::span<const uint8_t> cbor) {
  if (session_) {
    session_->DispatchProtocolCommand(call_id, method, cbor);
  }
}

void DevToolsSessionHost::DispatchProtocolResponse(
    blink::mojom::DevToolsMessagePtr message,
    int32_t /*call_id*/,
    blink::mojom::DevToolsSessionStatePtr /*updates*/) {
  // client_expects_binary_responses=false, so the data is JSON — forward it to
  // the WebSocket verbatim.
  base::span<const uint8_t> bytes = message->data;
  client_->SendRaw(std::string(bytes.begin(), bytes.end()));
}

void DevToolsSessionHost::DispatchProtocolNotification(
    blink::mojom::DevToolsMessagePtr message,
    blink::mojom::DevToolsSessionStatePtr /*updates*/) {
  base::span<const uint8_t> bytes = message->data;
  client_->SendRaw(std::string(bytes.begin(), bytes.end()));
}

}  // namespace liberation
