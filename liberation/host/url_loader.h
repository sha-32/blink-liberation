// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_URL_LOADER_H_
#define LIBERATION_HOST_URL_LOADER_H_

#include <memory>
#include <string>

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "url/gurl.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/bindings/unique_receiver_set.h"
#include "mojo/public/cpp/system/data_pipe.h"
#include "mojo/public/cpp/system/simple_watcher.h"
#include "net/base/io_buffer.h"
#include "net/url_request/url_request.h"
#include "services/network/public/mojom/url_loader.mojom.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"

namespace net {
class CookieStore;
class URLRequestContext;
}

namespace network {
struct ResourceRequest;
}

namespace liberation {

class ServiceWorkerContext;

// liberation/host's URL-loading subsystem. Bridges Blink's fetch path
// (network::mojom::URLLoaderFactory / URLLoader, called via the
// InterfaceBroker) directly to //net::URLRequest, with no
// //services/network indirection.
//
// Single-process design:
// - One URLRequestContext per factory, owned by the factory.
// - One URLLoaderImpl per in-flight request, owned by the factory's
//   UniqueReceiverSet (auto-destroyed when the receiver disconnects).
// - net::URLRequest runs on the main thread (no separate IO thread).
// - Response body flows through a Mojo data pipe; the producer end
//   is held by the loader, the consumer end is given to the client
//   via OnReceiveResponse.
//
// Dual-interface pattern (PLAN.md "Versions"):
// - Mojo path: URLLoaderImpl, URLLoaderFactory. Used by Blink today.
//   Deleted in liberation-N.
// - Direct path: URLLoaderHost. liberation-N keeps; populates as the
//   real direct-call API stabilizes. Empty for now.

// ------ Direct path (kept by vN) ----------------------------------------

class URLLoaderHost {
 public:
  URLLoaderHost(const URLLoaderHost&) = delete;
  URLLoaderHost& operator=(const URLLoaderHost&) = delete;
  virtual ~URLLoaderHost() = default;

 protected:
  URLLoaderHost() = default;
};

// ------ Mojo path (deleted by vN) ---------------------------------------

class URLLoaderImpl : public network::mojom::URLLoader,
                      public net::URLRequest::Delegate {
 public:
  URLLoaderImpl(net::URLRequestContext* context,
                const network::ResourceRequest& resource_request,
                mojo::PendingRemote<network::mojom::URLLoaderClient> client);

  URLLoaderImpl(const URLLoaderImpl&) = delete;
  URLLoaderImpl& operator=(const URLLoaderImpl&) = delete;

  ~URLLoaderImpl() override;

  // network::mojom::URLLoader.
  void FollowRedirect(
      const std::vector<std::string>& removed_headers,
      const net::HttpRequestHeaders& modified_headers,
      const net::HttpRequestHeaders& modified_cors_exempt_headers,
      const std::optional<GURL>& new_url) override;
  void SetPriority(net::RequestPriority priority,
                   int32_t intra_priority_value) override;

  // net::URLRequest::Delegate.
  void OnReceivedRedirect(net::URLRequest* request,
                          const net::RedirectInfo& redirect_info,
                          bool* defer_redirect) override;
  void OnResponseStarted(net::URLRequest* request, int net_error) override;
  void OnReadCompleted(net::URLRequest* request, int bytes_read) override;

 private:
  // Read loop: read into read_buffer_, write to producer_handle_, repeat.
  void StartReading();
  void OnDataPipeWritable(MojoResult result,
                          const mojo::HandleSignalsState& state);
  void HandleBytesRead(int bytes_read);
  bool WriteToPipe();
  void NotifyComplete(int net_error);

  std::unique_ptr<net::URLRequest> request_;
  mojo::Remote<network::mojom::URLLoaderClient> client_;

  // Response-body data pipe.
  mojo::ScopedDataPipeProducerHandle producer_handle_;
  std::unique_ptr<mojo::SimpleWatcher> producer_watcher_;

  // Read buffer + state for the current read.
  scoped_refptr<net::IOBufferWithSize> read_buffer_;
  size_t pending_write_offset_ = 0;
  size_t pending_write_size_ = 0;

  // Total body bytes delivered to the client pipe; reported in the completion
  // status's *_body_length (clients like SimpleURLLoader verify it).
  int64_t received_body_size_ = 0;

  bool response_sent_ = false;

  // For data: URLs, the response is delivered via a posted task (see
  // HandleDataUrl). Using a weak ptr keeps the call safe if the loader
  // is destroyed before the task fires.
  void HandleDataUrl(const GURL& url, const std::string& method);
  base::WeakPtrFactory<URLLoaderImpl> weak_factory_{this};
};

class URLLoaderFactory : public network::mojom::URLLoaderFactory {
 public:
  URLLoaderFactory();
  URLLoaderFactory(const URLLoaderFactory&) = delete;
  URLLoaderFactory& operator=(const URLLoaderFactory&) = delete;
  ~URLLoaderFactory() override;

  // The in-memory cookie store backing fetch's Set-Cookie path. The
  // URLRequestContext retains ownership; CookieHost takes a raw
  // pointer so document.cookie and fetch share one CookieMonster.
  net::CookieStore* cookie_store() const;

  // Bind a new pipe to this factory. Called from the InterfaceBroker
  // binder registration. Requests on this pipe are checked against the
  // service-worker registration map first (fetch interception, Phase 4.10e).
  void BindReceiver(
      mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver);

  // Like BindReceiver, but requests on this pipe bypass service-worker
  // interception. Used for the worker's own script/subresource loads, which
  // must not be intercepted by the very worker they're starting (infinite
  // loop). See EmbeddedWorker::MintURLLoaderFactory.
  void BindReceiverWithoutServiceWorker(
      mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver);

  // Installs the service-worker context consulted for interception. Set once
  // at bring-up by RuntimeInit; may be null (no interception).
  void SetServiceWorkerContext(ServiceWorkerContext* context) {
    service_worker_context_ = context;
  }

  // network::mojom::URLLoaderFactory.
  void CreateLoaderAndStart(
      mojo::PendingReceiver<network::mojom::URLLoader> loader,
      int32_t request_id,
      uint32_t options,
      const network::ResourceRequest& request,
      mojo::PendingRemote<network::mojom::URLLoaderClient> client,
      const net::MutableNetworkTrafficAnnotationTag& traffic_annotation)
      override;
  void Clone(mojo::PendingReceiver<network::mojom::URLLoaderFactory> factory)
      override;

 private:
  std::unique_ptr<net::URLRequestContext> context_;

  // Service-worker registration map consulted for fetch interception. Not
  // owned (process-lifetime). Null until SetServiceWorkerContext runs.
  raw_ptr<ServiceWorkerContext> service_worker_context_ = nullptr;

  // Holds the factory-side bindings (one per Blink call site). The per-
  // receiver bool context is "consult service worker": true for document
  // fetches, false for the worker's own loads.
  mojo::ReceiverSet<network::mojom::URLLoaderFactory, bool> receivers_;

  // Holds the per-request URLLoader bindings; auto-destroys the impl
  // when the consumer disconnects.
  mojo::UniqueReceiverSet<network::mojom::URLLoader> loaders_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_URL_LOADER_H_
