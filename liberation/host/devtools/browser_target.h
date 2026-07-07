// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_DEVTOOLS_BROWSER_TARGET_H_
#define LIBERATION_HOST_DEVTOOLS_BROWSER_TARGET_H_

#include <string>

#include "liberation/host/devtools/devtools_target.h"

namespace liberation {

// The browser-wide CDP target, served entirely host-side (no Blink agent).
// This is what Puppeteer/Playwright connect to first via the
// /json/version webSocketDebuggerUrl. Phase 4.12b answers the minimal command
// set a driver needs to connect and enumerate; richer Target.* behaviour
// (real targetInfos, attachToTarget against a worker) arrives in 4.12c when
// the target registry gains service-worker entries.
class BrowserTarget : public DevToolsTarget {
 public:
  explicit BrowserTarget(std::string guid);
  ~BrowserTarget() override;

  // DevToolsTarget:
  std::string id() const override;
  std::string type() const override;
  std::string title() const override;
  std::string url() const override;
  bool DispatchCommand(CdpSession* session,
                       int call_id,
                       const std::string& method,
                       const base::DictValue* params,
                       const std::string& raw_message) override;

 private:
  const std::string guid_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_DEVTOOLS_BROWSER_TARGET_H_
