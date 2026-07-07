// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/url_loader.h"

#include <utility>

#include "base/check.h"
#include "base/functional/bind.h"
#include "base/memory/scoped_refptr.h"
#include "base/sequence_checker.h"
#include "base/task/sequenced_task_runner.h"
#include "liberation/host/main_resource_loader.h"
#include "liberation/host/service_worker/service_worker_context.h"
#include "liberation/host/service_worker/service_worker_registration.h"
#include "liberation/host/service_worker/service_worker_version.h"
#include "net/base/data_url.h"
#include "net/base/io_buffer.h"
#include "net/base/net_errors.h"
#include "net/cookies/cookie_monster.h"
#include "net/cookies/cookie_store.h"
#include "net/http/http_response_headers.h"
#include "net/proxy_resolution/configured_proxy_resolution_service.h"
#include "net/url_request/redirect_info.h"
#include "net/url_request/url_request_context.h"
#include "net/url_request/url_request_context_builder.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/mojom/url_loader_completion_status.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "url/origin.h"

namespace liberation {

namespace {

// Default response-body data pipe capacity. Matches
// services/network/url_loader.cc's historical default; large enough to
// avoid frequent SHOULD_WAIT, small enough to keep memory bounded.
constexpr uint32_t kDataPipeCapacity = 64 * 1024;

// Read-buffer size per read call.
constexpr size_t kReadBufferSize = 32 * 1024;

}  // namespace

// ------ URLLoaderImpl ---------------------------------------------------

URLLoaderImpl::URLLoaderImpl(
    net::URLRequestContext* context,
    const network::ResourceRequest& resource_request,
    mojo::PendingRemote<network::mojom::URLLoaderClient> client)
    : client_(std::move(client)) {
  // data: URLs short-circuit net::URLRequest (no network handler is
  // registered for the scheme by URLRequestContextBuilder; upstream
  // handles data: at higher layers). Fast-path via DataURL helpers.
  if (resource_request.url.SchemeIs("data")) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&URLLoaderImpl::HandleDataUrl,
                       weak_factory_.GetWeakPtr(), resource_request.url,
                       resource_request.method));
    return;
  }

  // Translate the ResourceRequest into a net::URLRequest. v1 covers
  // method, URL, and headers; richer translation (uploads, referrer
  // policy, isolation keys, fetch metadata) lands as features need it.
  request_ = context->CreateRequest(
      resource_request.url, resource_request.priority, this,
      MISSING_TRAFFIC_ANNOTATION);
  request_->set_method(resource_request.method);
  request_->SetExtraRequestHeaders(resource_request.headers);

  request_->Start();
}

void URLLoaderImpl::HandleDataUrl(const GURL& url, const std::string& method) {
  std::string mime_type;
  std::string charset;
  std::string data;
  scoped_refptr<net::HttpResponseHeaders> headers;
  net::Error error = net::DataURL::BuildResponse(url, method, &mime_type,
                                                  &charset, &data, &headers);
  if (error != net::OK) {
    NotifyComplete(error);
    return;
  }

  // Build a data pipe sized to fit the body in one shot when possible.
  uint32_t pipe_capacity = static_cast<uint32_t>(
      std::max<size_t>(data.size(), kDataPipeCapacity));
  MojoCreateDataPipeOptions options{
      .struct_size = sizeof(MojoCreateDataPipeOptions),
      .flags = MOJO_CREATE_DATA_PIPE_FLAG_NONE,
      .element_num_bytes = 1,
      .capacity_num_bytes = pipe_capacity,
  };
  mojo::ScopedDataPipeConsumerHandle consumer_handle;
  if (mojo::CreateDataPipe(&options, producer_handle_, consumer_handle) !=
      MOJO_RESULT_OK) {
    NotifyComplete(net::ERR_INSUFFICIENT_RESOURCES);
    return;
  }

  auto response_head = network::mojom::URLResponseHead::New();
  response_head->headers = std::move(headers);
  response_head->mime_type = mime_type;
  response_head->charset = charset;

  client_->OnReceiveResponse(std::move(response_head),
                             std::move(consumer_handle),
                             /*cached_metadata=*/std::nullopt);
  response_sent_ = true;

  // Write the entire body. Synchronous data: bodies are typically small
  // (kilobytes); we don't bother with the watcher path.
  size_t written = 0;
  while (written < data.size()) {
    size_t bytes_written = 0;
    base::span<const uint8_t> chunk =
        base::as_byte_span(data).subspan(written);
    MojoResult result = producer_handle_->WriteData(
        chunk, MOJO_WRITE_DATA_FLAG_ALL_OR_NONE, bytes_written);
    if (result != MOJO_RESULT_OK) {
      NotifyComplete(net::ERR_ABORTED);
      return;
    }
    written += bytes_written;
    received_body_size_ += static_cast<int64_t>(bytes_written);
  }

  NotifyComplete(net::OK);
}

URLLoaderImpl::~URLLoaderImpl() = default;

void URLLoaderImpl::FollowRedirect(
    const std::vector<std::string>& /*removed_headers*/,
    const net::HttpRequestHeaders& /*modified_headers*/,
    const net::HttpRequestHeaders& /*modified_cors_exempt_headers*/,
    const std::optional<GURL>& /*new_url*/) {
  if (request_) {
    request_->FollowDeferredRedirect(/*removed_headers=*/{},
                                     /*modified_headers=*/{});
  }
}

void URLLoaderImpl::SetPriority(net::RequestPriority priority,
                                int32_t /*intra_priority_value*/) {
  if (request_) {
    request_->SetPriority(priority);
  }
}

void URLLoaderImpl::OnReceivedRedirect(net::URLRequest* /*request*/,
                                       const net::RedirectInfo& redirect_info,
                                       bool* defer_redirect) {
  // Defer; client must call FollowRedirect or cancel.
  *defer_redirect = true;

  auto response_head = network::mojom::URLResponseHead::New();
  response_head->headers = request_->response_headers();

  // URLRequestRedirectInfo is a [Native] mojom alias for net::RedirectInfo;
  // pass through directly.
  client_->OnReceiveRedirect(redirect_info, std::move(response_head));
}

void URLLoaderImpl::OnResponseStarted(net::URLRequest* /*request*/,
                                      int net_error) {
  if (net_error != net::OK) {
    NotifyComplete(net_error);
    return;
  }

  // Build a data pipe for the response body.
  MojoCreateDataPipeOptions options{
      .struct_size = sizeof(MojoCreateDataPipeOptions),
      .flags = MOJO_CREATE_DATA_PIPE_FLAG_NONE,
      .element_num_bytes = 1,
      .capacity_num_bytes = kDataPipeCapacity,
  };
  mojo::ScopedDataPipeConsumerHandle consumer_handle;
  if (mojo::CreateDataPipe(&options, producer_handle_, consumer_handle) !=
      MOJO_RESULT_OK) {
    NotifyComplete(net::ERR_INSUFFICIENT_RESOURCES);
    return;
  }

  producer_watcher_ = std::make_unique<mojo::SimpleWatcher>(
      FROM_HERE, mojo::SimpleWatcher::ArmingPolicy::MANUAL,
      base::SequencedTaskRunner::GetCurrentDefault());
  producer_watcher_->Watch(
      producer_handle_.get(),
      MOJO_HANDLE_SIGNAL_WRITABLE | MOJO_HANDLE_SIGNAL_PEER_CLOSED,
      MOJO_TRIGGER_CONDITION_SIGNALS_SATISFIED,
      base::BindRepeating(&URLLoaderImpl::OnDataPipeWritable,
                          base::Unretained(this)));

  auto response_head = network::mojom::URLResponseHead::New();
  response_head->headers = request_->response_headers();
  request_->GetMimeType(&response_head->mime_type);
  request_->GetCharset(&response_head->charset);

  client_->OnReceiveResponse(std::move(response_head),
                             std::move(consumer_handle),
                             /*cached_metadata=*/std::nullopt);
  response_sent_ = true;

  StartReading();
}

void URLLoaderImpl::OnReadCompleted(net::URLRequest* /*request*/,
                                    int bytes_read) {
  HandleBytesRead(bytes_read);
}

void URLLoaderImpl::StartReading() {
  read_buffer_ = base::MakeRefCounted<net::IOBufferWithSize>(kReadBufferSize);
  pending_write_offset_ = 0;
  pending_write_size_ = 0;
  int bytes_read = request_->Read(read_buffer_.get(), kReadBufferSize);
  if (bytes_read != net::ERR_IO_PENDING) {
    HandleBytesRead(bytes_read);
  }
}

void URLLoaderImpl::HandleBytesRead(int bytes_read) {
  if (bytes_read < 0) {
    NotifyComplete(bytes_read);
    return;
  }
  if (bytes_read == 0) {
    NotifyComplete(net::OK);
    return;
  }

  pending_write_offset_ = 0;
  pending_write_size_ = static_cast<size_t>(bytes_read);

  if (WriteToPipe()) {
    StartReading();
  }
  // Otherwise: pipe was full; the watcher will resume the write.
}

bool URLLoaderImpl::WriteToPipe() {
  while (pending_write_offset_ < pending_write_size_) {
    base::span<const uint8_t> bytes_to_write =
        read_buffer_->span().subspan(
            pending_write_offset_,
            pending_write_size_ - pending_write_offset_);
    size_t bytes_written = 0;
    MojoResult result = producer_handle_->WriteData(
        bytes_to_write, MOJO_WRITE_DATA_FLAG_NONE, bytes_written);

    if (result == MOJO_RESULT_OK) {
      pending_write_offset_ += bytes_written;
      received_body_size_ += static_cast<int64_t>(bytes_written);
      continue;
    }
    if (result == MOJO_RESULT_SHOULD_WAIT) {
      producer_watcher_->ArmOrNotify();
      return false;
    }
    // Pipe peer closed or some other failure — abort the request.
    NotifyComplete(net::ERR_ABORTED);
    return false;
  }
  return true;
}

void URLLoaderImpl::OnDataPipeWritable(
    MojoResult result,
    const mojo::HandleSignalsState& /*state*/) {
  if (result != MOJO_RESULT_OK) {
    NotifyComplete(net::ERR_ABORTED);
    return;
  }
  if (WriteToPipe()) {
    StartReading();
  }
}

void URLLoaderImpl::NotifyComplete(int net_error) {
  // Tear down the read path so further callbacks are no-ops.
  request_.reset();
  read_buffer_.reset();
  producer_watcher_.reset();
  producer_handle_.reset();

  if (!client_) {
    return;
  }
  network::URLLoaderCompletionStatus status(net_error);
  // Report the body size we actually delivered. Clients that verify the
  // contract (e.g. network::SimpleURLLoader) reject a completion whose
  // decoded_body_length disagrees with the bytes received on the pipe — the
  // default 0 looked like "fewer bytes than delivered" and surfaced as
  // ERR_UNEXPECTED. Blink's subresource loader doesn't check, which is why this
  // only bit the SimpleURLLoader-driven main-resource fetch (Phase 4.13d).
  status.encoded_data_length = received_body_size_;
  status.encoded_body_length = received_body_size_;
  status.decoded_body_length = received_body_size_;
  client_->OnComplete(status);
  client_.reset();
}

// ------ URLLoaderFactory ------------------------------------------------

URLLoaderFactory::URLLoaderFactory() {
  net::URLRequestContextBuilder builder;
  builder.set_user_agent("blink-shell/0.1 (Project Liberation)");
  // v1: direct connections only, no PAC / system proxy. Embedders that
  // want proxy support can configure URLRequestContextBuilder elsewhere
  // when the host exposes a build hook.
  builder.set_proxy_resolution_service(
      net::ConfiguredProxyResolutionService::CreateDirect());
  // Explicit in-memory CookieMonster. Owned by the URLRequestContext;
  // CookieHost takes a raw pointer to it via cookie_store() so the
  // fetch path and document.cookie share one store (PLAN.md "Versions"
  // notes one-CookieMonster v1).
  builder.SetCookieStore(std::make_unique<net::CookieMonster>(
      /*store=*/nullptr, /*net_log=*/nullptr));
  // data: and file: aren't registered at the URLRequest layer. data: is
  // fast-pathed in URLLoaderImpl via DataURL::BuildResponse. file:
  // support comes when an embedder needs it (Phase 4.7c).
  context_ = builder.Build();
}

URLLoaderFactory::~URLLoaderFactory() = default;

net::CookieStore* URLLoaderFactory::cookie_store() const {
  return context_->cookie_store();
}

void URLLoaderFactory::BindReceiver(
    mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver) {
  receivers_.Add(this, std::move(receiver), /*consult_service_worker=*/true);
}

void URLLoaderFactory::BindReceiverWithoutServiceWorker(
    mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver) {
  receivers_.Add(this, std::move(receiver), /*consult_service_worker=*/false);
}

void URLLoaderFactory::CreateLoaderAndStart(
    mojo::PendingReceiver<network::mojom::URLLoader> loader,
    int32_t /*request_id*/,
    uint32_t /*options*/,
    const network::ResourceRequest& request,
    mojo::PendingRemote<network::mojom::URLLoaderClient> client,
    const net::MutableNetworkTrafficAnnotationTag& /*traffic_annotation*/) {
  // Fetch interception (Phase 4.10e): if this pipe consults service workers
  // and the request URL falls under an active registration's scope, route
  // through the controller's fetch handler instead of straight to the
  // network. Restricted to http(s) — other schemes (data:, etc.) never match
  // a SW scope and skip the lookup.
  if (receivers_.current_context() && service_worker_context_ &&
      request.url.SchemeIsHTTPOrHTTPS()) {
    const blink::StorageKey key =
        blink::StorageKey::CreateFirstParty(url::Origin::Create(request.url));
    scoped_refptr<ServiceWorkerRegistration> registration =
        service_worker_context_->FindRegistrationForClientUrl(key, request.url);
    if (registration && registration->active_version()) {
      auto main_loader = std::make_unique<MainResourceLoader>(
          context_.get(), request,
          base::WrapRefCounted(registration->active_version()),
          std::move(client));
      loaders_.Add(std::move(main_loader), std::move(loader));
      return;
    }
  }

  auto impl = std::make_unique<URLLoaderImpl>(context_.get(), request,
                                              std::move(client));
  loaders_.Add(std::move(impl), std::move(loader));
}

void URLLoaderFactory::Clone(
    mojo::PendingReceiver<network::mojom::URLLoaderFactory> factory) {
  receivers_.Add(this, std::move(factory), receivers_.current_context());
}

}  // namespace liberation
