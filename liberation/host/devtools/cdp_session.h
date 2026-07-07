// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_DEVTOOLS_CDP_SESSION_H_
#define LIBERATION_HOST_DEVTOOLS_CDP_SESSION_H_

#include <string>

#include "base/memory/raw_ptr.h"

namespace base {
class DictValue;
}

namespace net {
class HttpServer;
}

namespace liberation {

class DevToolsTarget;

// One CDP client connection — the bridge between a single WebSocket and a
// DevToolsTarget. Parses incoming JSON commands, routes them to the target,
// and serializes responses / errors / events back out the socket.
//
// Phase 4.12b: a session is bound to the host-side BrowserTarget. 4.12c binds
// sessions to a WorkerTarget and adds fall-through forwarding to Blink.
//
// Threading: created, used, and destroyed on the host main thread (the
// net::HttpServer's thread). Not thread-safe.
class CdpSession {
 public:
  // |server| and |target| must outlive this session (both are owned by
  // DevToolsServer). |connection_id| is the net::HttpServer connection.
  CdpSession(net::HttpServer* server,
             int connection_id,
             DevToolsTarget* target);
  ~CdpSession();

  CdpSession(const CdpSession&) = delete;
  CdpSession& operator=(const CdpSession&) = delete;

  // Feed one incoming WebSocket text frame (a CDP command message).
  void OnMessage(const std::string& data);

  // Reply helpers used by targets.
  void SendResult(int call_id, base::DictValue result);
  void SendError(int call_id, int code, const std::string& message);
  void SendEvent(const std::string& method, base::DictValue params);

  // Relay a fully-formed CDP message verbatim (4.12c forwards Blink's
  // already-serialized responses/notifications this way).
  void SendRaw(const std::string& cdp_json);

  int connection_id() const { return connection_id_; }

 private:
  void Send(const std::string& cdp_json);

  raw_ptr<net::HttpServer> server_;
  const int connection_id_;
  raw_ptr<DevToolsTarget> target_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_DEVTOOLS_CDP_SESSION_H_
