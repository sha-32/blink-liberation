// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_DEVTOOLS_WORKER_TARGET_H_
#define LIBERATION_HOST_DEVTOOLS_WORKER_TARGET_H_

#include <memory>
#include <string>

#include "liberation/host/devtools/devtools_target.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "third_party/blink/public/mojom/devtools/devtools_agent.mojom.h"
#include "url/gurl.h"

namespace liberation {

class DevToolsSessionHost;

// A CDP target backed by a real Blink DevToolsAgent — in v1, a service worker
// (the one in-Blink execution context the host boots). Forwards CDP commands
// to the agent and relays its responses/notifications back to the client.
//
// Also implements the trivial browser side of blink.mojom.DevToolsAgentHost
// (the agent's out-of-band channel): v1 only needs to hold the receiver so the
// agent has a live peer; ChildTargetCreated and the debugger-paused histograms
// are no-ops.
//
// Threading: created and used on the host main thread (where
// OnReadyForInspection delivers the agent endpoints).
class WorkerTarget : public DevToolsTarget,
                     public blink::mojom::DevToolsAgentHost {
 public:
  WorkerTarget(
      std::string id,
      GURL url,
      mojo::PendingRemote<blink::mojom::DevToolsAgent> agent,
      mojo::PendingReceiver<blink::mojom::DevToolsAgentHost> agent_host);
  ~WorkerTarget() override;

  WorkerTarget(const WorkerTarget&) = delete;
  WorkerTarget& operator=(const WorkerTarget&) = delete;

  // DevToolsTarget:
  std::string id() const override;
  std::string type() const override;
  std::string title() const override;
  std::string url() const override;
  void AttachClient(CdpSession* session) override;
  void DetachClient(CdpSession* session) override;
  bool DispatchCommand(CdpSession* session,
                       int call_id,
                       const std::string& method,
                       const base::DictValue* params,
                       const std::string& raw_message) override;

  // blink::mojom::DevToolsAgentHost (out-of-band channel; v1 no-ops):
  void ChildTargetCreated(
      mojo::PendingRemote<blink::mojom::DevToolsAgent> worker_devtools_agent,
      mojo::PendingReceiver<blink::mojom::DevToolsAgentHost>
          worker_devtools_agent_host,
      const GURL& url,
      const std::string& name,
      const base::UnguessableToken& devtools_worker_token,
      bool waiting_for_debugger,
      blink::mojom::DevToolsExecutionContextType context_type) override;
  void MainThreadDebuggerPaused() override;
  void MainThreadDebuggerResumed() override;
  void BringToForeground() override;

 private:
  void OnAgentDisconnected();

  const std::string id_;
  const GURL url_;
  mojo::Remote<blink::mojom::DevToolsAgent> agent_;
  mojo::Receiver<blink::mojom::DevToolsAgentHost> agent_host_receiver_{this};

  // The bridge for the currently-attached client (v1: at most one).
  std::unique_ptr<DevToolsSessionHost> session_host_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_DEVTOOLS_WORKER_TARGET_H_
