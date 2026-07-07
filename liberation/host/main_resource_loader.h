// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_MAIN_RESOURCE_LOADER_H_
#define LIBERATION_HOST_MAIN_RESOURCE_LOADER_H_

#include <memory>

#include "base/memory/scoped_refptr.h"
#include "liberation/host/fetch_dispatcher.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/mojom/url_loader.mojom.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"

namespace net {
class URLRequestContext;
}

namespace liberation {

class ServiceWorkerVersion;
class URLLoaderImpl;

// A network::mojom::URLLoader that routes a request through a controller
// service worker's fetch handler before the network (Phase 4.10e). Created by
// URLLoaderFactory when an incoming request matches an active SW registration.
//
// Flow: dispatch a FetchEvent (via FetchDispatcher); if the worker responds
// (respondWith), proxy that response to the client; if it declines (fallback)
// or no worker is available, fall through to a plain net::URLRequest load via
// URLLoaderImpl.
//
// Owned by the URLLoaderFactory's UniqueReceiverSet; destroyed when the client
// drops the loader.
class MainResourceLoader : public network::mojom::URLLoader,
                           public FetchDispatcher::Delegate {
 public:
  MainResourceLoader(
      net::URLRequestContext* fallback_context,
      const network::ResourceRequest& request,
      scoped_refptr<ServiceWorkerVersion> version,
      mojo::PendingRemote<network::mojom::URLLoaderClient> client);

  MainResourceLoader(const MainResourceLoader&) = delete;
  MainResourceLoader& operator=(const MainResourceLoader&) = delete;

  ~MainResourceLoader() override;

  // network::mojom::URLLoader:
  void FollowRedirect(
      const std::vector<std::string>& removed_headers,
      const net::HttpRequestHeaders& modified_headers,
      const net::HttpRequestHeaders& modified_cors_exempt_headers,
      const std::optional<GURL>& new_url) override;
  void SetPriority(net::RequestPriority priority,
                   int32_t intra_priority_value) override;

 private:
  // FetchDispatcher::Delegate:
  void OnFetchResponse(network::mojom::URLResponseHeadPtr head,
                       mojo::ScopedDataPipeConsumerHandle body) override;
  void OnFetchResponseComplete(int net_error) override;
  void OnFetchFallback() override;
  void OnFetchError(int net_error) override;

  const raw_ptr<net::URLRequestContext> fallback_context_;
  const network::ResourceRequest request_;

  // Held until we know the outcome: bound to client_ for an SW response, or
  // moved into the fallback URLLoaderImpl for a network load.
  mojo::PendingRemote<network::mojom::URLLoaderClient> pending_client_;
  mojo::Remote<network::mojom::URLLoaderClient> client_;

  std::unique_ptr<FetchDispatcher> dispatcher_;
  std::unique_ptr<URLLoaderImpl> fallback_loader_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_MAIN_RESOURCE_LOADER_H_
