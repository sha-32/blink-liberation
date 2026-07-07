// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_DEVTOOLS_DEVTOOLS_SESSION_HOST_H_
#define LIBERATION_HOST_DEVTOOLS_DEVTOOLS_SESSION_HOST_H_

#include <stdint.h>

#include <string>

#include "base/containers/span.h"
#include "base/memory/raw_ptr.h"
#include "mojo/public/cpp/bindings/associated_receiver.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "third_party/blink/public/mojom/devtools/devtools_agent.mojom.h"

namespace liberation {

class CdpSession;

// The browser side of one attached CDP session against a Blink DevToolsAgent.
// Implements blink.mojom.DevToolsSessionHost (receives responses/notifications
// from the agent) and owns the three endpoints AttachDevToolsSession wires:
//
//   - this DevToolsSessionHost  (associated remote → handed to the agent)
//   - a DevToolsSession         (associated remote ← commands to the agent)
//   - an io DevToolsSession     (non-associated; bound so attach matches what
//                                Blink expects, but v1 routes every command on
//                                the regular session)
//
// Mirrors upstream content::DevToolsSession's AttachToAgent dance, trimmed to
// the single-process case (no reattach state, no cross-process navigation).
//
// Threading: created/used/destroyed on the host main thread. The associated
// endpoints associate with the agent's message pipe at AttachTo() time (no
// EnableUnassociatedUsage needed — they are sent pending-association as the
// call's arguments, exactly as upstream does).
class DevToolsSessionHost : public blink::mojom::DevToolsSessionHost {
 public:
  // |client| receives the JSON responses/notifications and must outlive this.
  explicit DevToolsSessionHost(CdpSession* client);
  ~DevToolsSessionHost() override;

  DevToolsSessionHost(const DevToolsSessionHost&) = delete;
  DevToolsSessionHost& operator=(const DevToolsSessionHost&) = delete;

  // Runs AttachDevToolsSession on |agent|, binding this as the session host.
  // The client is treated as untrusted-equivalent (client_is_trusted=true so
  // automation has full access) and JSON-encoded (client_expects_binary=false),
  // so responses arrive as JSON ready to forward to the WebSocket.
  void AttachTo(blink::mojom::DevToolsAgent* agent);

  // Forwards a CBOR-encoded CDP command to the agent's regular session.
  void DispatchCommand(int call_id,
                       const std::string& method,
                       base::span<const uint8_t> cbor_message);

  // blink::mojom::DevToolsSessionHost:
  void DispatchProtocolResponse(
      blink::mojom::DevToolsMessagePtr message,
      int32_t call_id,
      blink::mojom::DevToolsSessionStatePtr updates) override;
  void DispatchProtocolNotification(
      blink::mojom::DevToolsMessagePtr message,
      blink::mojom::DevToolsSessionStatePtr updates) override;

 private:
  raw_ptr<CdpSession> client_;

  mojo::AssociatedReceiver<blink::mojom::DevToolsSessionHost> receiver_{this};
  mojo::AssociatedRemote<blink::mojom::DevToolsSession> session_;
  mojo::Remote<blink::mojom::DevToolsSession> io_session_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_DEVTOOLS_DEVTOOLS_SESSION_HOST_H_
