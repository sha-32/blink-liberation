// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/devtools/cdp_session.h"

#include <optional>
#include <utility>

#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/values.h"
#include "liberation/host/devtools/devtools_target.h"
#include "net/server/http_server.h"
#include "net/traffic_annotation/network_traffic_annotation.h"

namespace liberation {

namespace {

// JSON-RPC-ish error codes, matching the CDP front-end's expectations.
constexpr int kParseError = -32700;
constexpr int kInvalidRequest = -32600;
constexpr int kMethodNotFound = -32601;

constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("liberation_devtools_cdp_session", R"(
        semantics {
          sender: "Liberation DevTools Server"
          description:
            "Chrome DevTools Protocol responses, errors, and events sent to a "
            "local DevTools/Puppeteer/Playwright client over a loopback "
            "WebSocket."
          trigger:
            "A CDP command arrived on the WebSocket, or a target produced an "
            "event."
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

CdpSession::CdpSession(net::HttpServer* server,
                       int connection_id,
                       DevToolsTarget* target)
    : server_(server), connection_id_(connection_id), target_(target) {
  target_->AttachClient(this);
}

CdpSession::~CdpSession() {
  target_->DetachClient(this);
}

void CdpSession::OnMessage(const std::string& data) {
  std::optional<base::Value> parsed =
      base::JSONReader::Read(data, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    SendError(0, kParseError, "Message must be a JSON object");
    return;
  }
  const base::DictValue& dict = parsed->GetDict();
  std::optional<int> call_id = dict.FindInt("id");
  const std::string* method = dict.FindString("method");
  if (!call_id || !method) {
    SendError(call_id.value_or(0), kInvalidRequest,
              "Message must have integer 'id' and string 'method'");
    return;
  }
  const base::DictValue* params = dict.FindDict("params");
  if (!target_->DispatchCommand(this, *call_id, *method, params, data)) {
    SendError(*call_id, kMethodNotFound, "'" + *method + "' wasn't found");
  }
}

void CdpSession::SendResult(int call_id, base::DictValue result) {
  base::DictValue msg;
  msg.Set("id", call_id);
  msg.Set("result", std::move(result));
  Send(base::WriteJson(msg).value_or("{}"));
}

void CdpSession::SendError(int call_id, int code, const std::string& message) {
  base::DictValue error;
  error.Set("code", code);
  error.Set("message", message);
  base::DictValue msg;
  msg.Set("id", call_id);
  msg.Set("error", std::move(error));
  Send(base::WriteJson(msg).value_or("{}"));
}

void CdpSession::SendEvent(const std::string& method, base::DictValue params) {
  base::DictValue msg;
  msg.Set("method", method);
  msg.Set("params", std::move(params));
  Send(base::WriteJson(msg).value_or("{}"));
}

void CdpSession::SendRaw(const std::string& cdp_json) {
  Send(cdp_json);
}

void CdpSession::Send(const std::string& cdp_json) {
  server_->SendOverWebSocket(connection_id_, cdp_json, kTrafficAnnotation);
}

}  // namespace liberation
