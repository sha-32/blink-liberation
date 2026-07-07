// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/main_resource_loader.h"

#include <utility>

#include "liberation/host/service_worker/service_worker_version.h"
#include "liberation/host/url_loader.h"
#include "net/base/net_errors.h"
#include "services/network/public/mojom/url_loader_completion_status.mojom.h"

namespace liberation {

MainResourceLoader::MainResourceLoader(
    net::URLRequestContext* fallback_context,
    const network::ResourceRequest& request,
    scoped_refptr<ServiceWorkerVersion> version,
    mojo::PendingRemote<network::mojom::URLLoaderClient> client)
    : fallback_context_(fallback_context),
      request_(request),
      pending_client_(std::move(client)) {
  dispatcher_ = std::make_unique<FetchDispatcher>(request_, std::move(version),
                                                  this);
  dispatcher_->Start();
}

MainResourceLoader::~MainResourceLoader() = default;

void MainResourceLoader::FollowRedirect(
    const std::vector<std::string>& removed_headers,
    const net::HttpRequestHeaders& modified_headers,
    const net::HttpRequestHeaders& modified_cors_exempt_headers,
    const std::optional<GURL>& new_url) {
  if (fallback_loader_) {
    fallback_loader_->FollowRedirect(removed_headers, modified_headers,
                                     modified_cors_exempt_headers, new_url);
  }
}

void MainResourceLoader::SetPriority(net::RequestPriority priority,
                                     int32_t intra_priority_value) {
  if (fallback_loader_) {
    fallback_loader_->SetPriority(priority, intra_priority_value);
  }
}

void MainResourceLoader::OnFetchResponse(
    network::mojom::URLResponseHeadPtr head,
    mojo::ScopedDataPipeConsumerHandle body) {
  client_.Bind(std::move(pending_client_));
  client_->OnReceiveResponse(std::move(head), std::move(body),
                             /*cached_metadata=*/std::nullopt);
}

void MainResourceLoader::OnFetchResponseComplete(int net_error) {
  if (client_) {
    client_->OnComplete(network::URLLoaderCompletionStatus(net_error));
  }
}

void MainResourceLoader::OnFetchFallback() {
  // The worker declined to respond — do a plain network load, handing the
  // client off to a URLLoaderImpl. (This path doesn't re-consult the SW, so
  // there's no interception loop.)
  fallback_loader_ = std::make_unique<URLLoaderImpl>(
      fallback_context_, request_, std::move(pending_client_));
}

void MainResourceLoader::OnFetchError(int net_error) {
  client_.Bind(std::move(pending_client_));
  client_->OnComplete(network::URLLoaderCompletionStatus(net_error));
}

}  // namespace liberation
