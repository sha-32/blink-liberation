// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_DEVTOOLS_DEVTOOLS_TARGET_H_
#define LIBERATION_HOST_DEVTOOLS_DEVTOOLS_TARGET_H_

#include <string>

namespace base {
class DictValue;
}

namespace liberation {

class CdpSession;

// A debuggable entity exposed over the Chrome DevTools Protocol — the browser
// itself, a service worker, and (once the LocalFrameClient adapter exists) a
// page. Abstracts what upstream split across DevToolsAgentHost subclasses.
//
// Phase 4.12b adds the host-side BrowserTarget (commands answered entirely in
// the host); 4.12c adds the Blink-bridging WorkerTarget (commands forwarded to
// a service worker's DevToolsAgent).
class DevToolsTarget {
 public:
  virtual ~DevToolsTarget() = default;

  // Discovery metadata (the /json/list fields).
  virtual std::string id() const = 0;
  virtual std::string type() const = 0;  // "browser", "service_worker", ...
  virtual std::string title() const = 0;
  virtual std::string url() const = 0;

  // A CDP client attached/detached over |session|. Host-side targets need no
  // per-attach state; Blink-bridging targets (4.12c) override to run the
  // AttachDevToolsSession choreography.
  virtual void AttachClient(CdpSession* /*session*/) {}
  virtual void DetachClient(CdpSession* /*session*/) {}

  // Handle one CDP command. Return true if a response or error was sent via
  // |session|; return false for a host-side target to fall through (CdpSession
  // then replies method-not-found). A Blink-bridging target (WorkerTarget)
  // forwards the command to its agent and always returns true. |params| may be
  // null; |raw_message| is the original JSON command (a WorkerTarget transcodes
  // it to CBOR for the agent).
  virtual bool DispatchCommand(CdpSession* session,
                               int call_id,
                               const std::string& method,
                               const base::DictValue* params,
                               const std::string& raw_message) = 0;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_DEVTOOLS_DEVTOOLS_TARGET_H_
