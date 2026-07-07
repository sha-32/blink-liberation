// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/devtools/devtools_server.h"

#include <optional>
#include <utility>

#include "base/memory/ptr_util.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/unguessable_token.h"
#include "base/values.h"
#include "base/json/json_writer.h"
#include "liberation/host/devtools/cdp_session.h"
#include "liberation/host/devtools/devtools_constants.h"
#include "liberation/host/devtools/devtools_target.h"
#include "liberation/host/devtools/worker_target.h"
#include "net/base/ip_address.h"
#include "net/base/ip_endpoint.h"
#include "net/base/net_errors.h"
#include "net/server/http_server_request_info.h"
#include "net/socket/tcp_server_socket.h"
#include "net/traffic_annotation/network_traffic_annotation.h"

namespace liberation {

namespace {

constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("liberation_devtools_server", R"(
        semantics {
          sender: "Liberation DevTools Server"
          description:
            "The in-process Chrome DevTools Protocol endpoint. Serves /json "
            "discovery responses and CDP messages over a loopback WebSocket "
            "to a local DevTools/Puppeteer/Playwright client."
          trigger: "Started when --remote-debugging-port is passed."
          data: "Chrome DevTools Protocol messages."
          destination: LOCAL
        }
        policy {
          cookies_allowed: NO
          setting:
            "Disabled by default; enabled only by the --remote-debugging-port "
            "command-line flag."
          policy_exception_justification:
            "Local debugging endpoint bound to loopback only."
        })");

}  // namespace

// static
std::unique_ptr<DevToolsServer> DevToolsServer::CreateAndListen(uint16_t port) {
  auto listen_socket =
      std::make_unique<net::TCPServerSocket>(/*net_log=*/nullptr,
                                             net::NetLogSource());
  // Loopback only — a CDP endpoint is an open door; never listen off-host.
  int rv = listen_socket->Listen(
      net::IPEndPoint(net::IPAddress::IPv4Localhost(), port),
      /*backlog=*/5, /*ipv6_only=*/std::nullopt);
  if (rv != net::OK) {
    return nullptr;
  }

  auto server = base::WrapUnique(new DevToolsServer());
  server->server_ =
      std::make_unique<net::HttpServer>(std::move(listen_socket), server.get());

  net::IPEndPoint bound;
  if (server->server_->GetLocalAddress(&bound) != net::OK) {
    return nullptr;
  }
  server->port_ = bound.port();
  return server;
}

DevToolsServer::DevToolsServer()
    : browser_guid_(base::UnguessableToken::Create().ToString()),
      browser_target_(browser_guid_) {}

DevToolsServer::~DevToolsServer() = default;

void DevToolsServer::OnConnect(int /*connection_id*/) {}

void DevToolsServer::OnHttpRequest(int connection_id,
                                   const net::HttpServerRequestInfo& info) {
  const std::string& path = info.path;
  if (path == "/json/version") {
    server_->Send200(connection_id, VersionJson(),
                     "application/json; charset=UTF-8", kTrafficAnnotation);
    return;
  }
  if (path == "/json" || path == "/json/list" || path == "/json/list/") {
    server_->Send200(connection_id, ListJson(),
                     "application/json; charset=UTF-8", kTrafficAnnotation);
    return;
  }
  server_->Send404(connection_id, kTrafficAnnotation);
}

void DevToolsServer::OnWebSocketRequest(
    int connection_id,
    const net::HttpServerRequestInfo& info) {
  // 4.12a accepts the browser-target upgrade so the transport handshake is
  // exercised end-to-end; per-connection CDP sessions land in 4.12b. Any
  // other path (no real targets exist yet) is rejected.
  DevToolsTarget* target = nullptr;
  if (info.path == "/devtools/browser" ||
      info.path == base::StrCat({"/devtools/browser/", browser_guid_})) {
    target = &browser_target_;
  } else {
    constexpr char kPagePrefix[] = "/devtools/page/";
    if (info.path.starts_with(kPagePrefix)) {
      const std::string id = info.path.substr(std::string(kPagePrefix).size());
      auto it = worker_targets_.find(id);
      if (it != worker_targets_.end()) {
        target = it->second.get();
      }
    }
  }
  if (!target) {
    server_->Send404(connection_id, kTrafficAnnotation);
    return;
  }
  server_->AcceptWebSocket(connection_id, info, kTrafficAnnotation);
  sessions_[connection_id] =
      std::make_unique<CdpSession>(server_.get(), connection_id, target);
}

void DevToolsServer::OnWebSocketMessage(int connection_id, std::string data) {
  auto it = sessions_.find(connection_id);
  if (it != sessions_.end()) {
    it->second->OnMessage(data);
  }
}

void DevToolsServer::OnClose(int connection_id) {
  sessions_.erase(connection_id);
}

std::string DevToolsServer::VersionJson() const {
  base::DictValue dict;
  dict.Set("Browser", devtools::kProductVersion);
  dict.Set("Protocol-Version", devtools::kProtocolVersion);
  dict.Set("User-Agent", devtools::kUserAgent);
  dict.Set("WebKit-Version", devtools::kWebKitVersion);
  dict.Set("webSocketDebuggerUrl",
           WebSocketDebuggerUrl(base::StrCat({"/devtools/browser/",
                                              browser_guid_})));
  return base::WriteJson(dict).value_or("{}");
}

std::string DevToolsServer::ListJson() const {
  // Service-worker targets (4.12c). The browser target is reached via
  // /json/version's webSocketDebuggerUrl, not listed here.
  base::ListValue list;
  for (const auto& [id, target] : worker_targets_) {
    base::DictValue entry;
    entry.Set("id", id);
    entry.Set("type", target->type());
    entry.Set("title", target->title());
    entry.Set("url", target->url());
    entry.Set("webSocketDebuggerUrl",
              WebSocketDebuggerUrl(base::StrCat({"/devtools/page/", id})));
    list.Append(std::move(entry));
  }
  return base::WriteJson(list).value_or("[]");
}

void DevToolsServer::RegisterWorkerTarget(
    const std::string& id,
    const GURL& url,
    mojo::PendingRemote<blink::mojom::DevToolsAgent> agent,
    mojo::PendingReceiver<blink::mojom::DevToolsAgentHost> agent_host) {
  worker_targets_[id] = std::make_unique<WorkerTarget>(
      id, url, std::move(agent), std::move(agent_host));
}

std::string DevToolsServer::WebSocketDebuggerUrl(
    const std::string& path) const {
  return base::StrCat(
      {"ws://127.0.0.1:", base::NumberToString(port_), path});
}

}  // namespace liberation
