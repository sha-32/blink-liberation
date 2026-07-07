// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_VIEW_WEB_VIEW_CLIENT_H_
#define LIBERATION_HOST_VIEW_WEB_VIEW_CLIENT_H_

#include "third_party/blink/public/web/web_view_client.h"

namespace liberation {

// Minimal blink::WebViewClient. The interface is tiny (4 methods, all
// defaulted); the View owns this object and the WebView's lifetime, so
// OnDestruct is a no-op (we close the WebView explicitly).
class WebViewClientImpl : public blink::WebViewClient {
 public:
  WebViewClientImpl() = default;
  ~WebViewClientImpl() override = default;

  // blink::WebViewClient:
  void OnDestruct() override {}
};

}  // namespace liberation

#endif  // LIBERATION_HOST_VIEW_WEB_VIEW_CLIENT_H_
