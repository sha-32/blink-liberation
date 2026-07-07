// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/devtools/browser_target.h"

#include <utility>

#include "base/values.h"
#include "liberation/host/devtools/cdp_session.h"
#include "liberation/host/devtools/devtools_constants.h"

namespace liberation {

BrowserTarget::BrowserTarget(std::string guid) : guid_(std::move(guid)) {}

BrowserTarget::~BrowserTarget() = default;

std::string BrowserTarget::id() const {
  return guid_;
}

std::string BrowserTarget::type() const {
  return "browser";
}

std::string BrowserTarget::title() const {
  return "Liberation Browser";
}

std::string BrowserTarget::url() const {
  return std::string();
}

bool BrowserTarget::DispatchCommand(CdpSession* session,
                                    int call_id,
                                    const std::string& method,
                                    const base::DictValue* /*params*/,
                                    const std::string& /*raw_message*/) {
  if (method == "Browser.getVersion") {
    base::DictValue result;
    result.Set("protocolVersion", devtools::kProtocolVersion);
    result.Set("product", devtools::kProductVersion);
    result.Set("revision", "@149.0.7827.10");
    result.Set("userAgent", devtools::kUserAgent);
    result.Set("jsVersion", "");
    session->SendResult(call_id, std::move(result));
    return true;
  }

  if (method == "Target.getTargets") {
    // No page/worker targets exist in 4.12b; the browser target itself is
    // reached via the /json/version webSocketDebuggerUrl, not listed here.
    // 4.12c populates this from the service-worker target registry.
    base::DictValue result;
    result.Set("targetInfos", base::ListValue());
    session->SendResult(call_id, std::move(result));
    return true;
  }

  if (method == "Target.setDiscoverTargets" ||
      method == "Target.setAutoAttach" ||
      method == "Target.setRemoteLocations") {
    // Accepted; with no discoverable targets yet there are no targetCreated
    // events to emit. 4.12c emits them as service workers register.
    session->SendResult(call_id, base::DictValue());
    return true;
  }

  if (method == "Target.attachToBrowserTarget") {
    base::DictValue result;
    result.Set("sessionId", guid_ + ".browser");
    session->SendResult(call_id, std::move(result));
    return true;
  }

  return false;  // Unknown browser-domain method → CdpSession replies error.
}

}  // namespace liberation
