// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_DEVTOOLS_DEVTOOLS_SERVER_H_
#define LIBERATION_HOST_DEVTOOLS_DEVTOOLS_SERVER_H_

#include <stdint.h>

#include <map>
#include <memory>
#include <string>

#include "liberation/host/devtools/browser_target.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "net/server/http_server.h"
#include "third_party/blink/public/mojom/devtools/devtools_agent.mojom-forward.h"
#include "url/gurl.h"

namespace liberation {

class CdpSession;
class WorkerTarget;

// The in-process Chrome DevTools Protocol (CDP) endpoint.
//
// Phase 4.12a stands up the transport + discovery only: it owns a
// net::HttpServer listening on loopback, serves the /json discovery
// endpoints (/json/version, /json[/list]), and accepts WebSocket upgrades
// on /devtools/browser. CDP sessions and real targets land in 4.12b+.
//
// In a single-process, in-Blink host the renderer side of DevTools is
// already in this process, so this server is mostly a dumb pipe: it will
// forward CDP commands to Blink's in-renderer DevToolsAgent and relay
// responses back out the socket. See
// specs/liberating-blink/4.12-devtools-server.md for the full plan.
//
// Threading: constructed and used on the host main thread, whose task
// executor runs a base::MessagePumpType::IO loop (net sockets require it).
// Not thread-safe.
class DevToolsServer : public net::HttpServer::Delegate {
 public:
  // Starts listening on 127.0.0.1:<port>. A port of 0 picks an ephemeral
  // port (the resolved value is then available via port()). Returns null if
  // the socket failed to listen.
  static std::unique_ptr<DevToolsServer> CreateAndListen(uint16_t port);

  ~DevToolsServer() override;

  DevToolsServer(const DevToolsServer&) = delete;
  DevToolsServer& operator=(const DevToolsServer&) = delete;

  // The actually-bound port (resolved if 0 was requested), or 0 if the
  // server is not listening.
  uint16_t port() const { return port_; }

  // The per-process browser target GUID, used in the browser
  // webSocketDebuggerUrl and the DevToolsActivePort file.
  const std::string& browser_guid() const { return browser_guid_; }

  // Registers a service-worker CDP target, captured from the worker's
  // EmbeddedWorkerInstanceHost.OnReadyForInspection. The target appears in
  // /json/list and is attachable at /devtools/page/<id>. Called on the main
  // thread by the ServiceWorkerContext's DevTools binder (see runtime_init).
  void RegisterWorkerTarget(
      const std::string& id,
      const GURL& url,
      mojo::PendingRemote<blink::mojom::DevToolsAgent> agent,
      mojo::PendingReceiver<blink::mojom::DevToolsAgentHost> agent_host);

  // net::HttpServer::Delegate:
  void OnConnect(int connection_id) override;
  void OnHttpRequest(int connection_id,
                     const net::HttpServerRequestInfo& info) override;
  void OnWebSocketRequest(int connection_id,
                          const net::HttpServerRequestInfo& info) override;
  void OnWebSocketMessage(int connection_id, std::string data) override;
  void OnClose(int connection_id) override;

 private:
  DevToolsServer();

  // JSON bodies for the discovery endpoints.
  std::string VersionJson() const;
  std::string ListJson() const;

  // "ws://127.0.0.1:<port><path>".
  std::string WebSocketDebuggerUrl(const std::string& path) const;

  std::unique_ptr<net::HttpServer> server_;
  uint16_t port_ = 0;
  std::string browser_guid_;

  // The browser-wide target, served host-side. Declared after browser_guid_
  // so it can be constructed from it (member init order = declaration order).
  BrowserTarget browser_target_;

  // Service-worker targets, keyed by target id (the devtools worker token).
  std::map<std::string, std::unique_ptr<WorkerTarget>> worker_targets_;

  // Active CDP client connections, keyed by net::HttpServer connection id.
  std::map<int, std::unique_ptr<CdpSession>> sessions_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_DEVTOOLS_DEVTOOLS_SERVER_H_
