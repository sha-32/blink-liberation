// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/fetch_dispatcher.h"

#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "liberation/host/service_worker/service_worker_version.h"
#include "net/base/net_errors.h"
#include "net/http/http_response_headers.h"
#include "net/http/http_util.h"
#include "services/network/public/cpp/data_element.h"
#include "third_party/blink/public/mojom/fetch/fetch_api_request.mojom.h"
#include "third_party/blink/public/mojom/fetch/fetch_api_response.mojom.h"
#include "third_party/blink/public/mojom/service_worker/dispatch_fetch_event_params.mojom.h"

namespace liberation {

namespace {

// Body data pipe capacity for blob / empty responses.
constexpr uint32_t kBodyPipeCapacity = 64 * 1024;

}  // namespace

FetchDispatcher::FetchDispatcher(const network::ResourceRequest& request,
                                 scoped_refptr<ServiceWorkerVersion> version,
                                 Delegate* delegate)
    : request_(request), version_(std::move(version)), delegate_(delegate) {}

FetchDispatcher::~FetchDispatcher() = default;

void FetchDispatcher::Start() {
  // Build the FetchEvent request from the incoming ResourceRequest. v1 carries
  // URL + method; the handler reads event.request.url. Headers/body are left
  // at defaults (the smoke path doesn't need them) — all nullable or
  // value-typed, so the message serializes cleanly.
  auto fetch_request = blink::mojom::FetchAPIRequest::New();
  fetch_request->url = request_.url;
  fetch_request->method = request_.method;
  fetch_request->mode = network::mojom::RequestMode::kNavigate;
  fetch_request->is_main_resource_load = true;
  fetch_request->destination = network::mojom::RequestDestination::kDocument;
  fetch_request->frame_type = blink::mojom::RequestContextFrameType::kTopLevel;
  fetch_request->credentials_mode = network::mojom::CredentialsMode::kInclude;

  auto params = blink::mojom::DispatchFetchEventParams::New();
  params->request = std::move(fetch_request);
  params->client_id = std::string();
  params->resulting_client_id = std::string();

  version_->DispatchFetchEvent(
      std::move(params), response_callback_receiver_.BindNewPipeAndPassRemote(),
      base::BindOnce(&FetchDispatcher::OnFetchEventFinished,
                     weak_factory_.GetWeakPtr()));
}

network::mojom::URLResponseHeadPtr FetchDispatcher::BuildResponseHead(
    const blink::mojom::FetchAPIResponse& response) {
  auto head = network::mojom::URLResponseHead::New();

  std::string raw = base::StrCat(
      {"HTTP/1.1 ", base::NumberToString(response.status_code), " ",
       response.status_text, "\r\n"});
  for (const auto& header : response.headers) {
    raw = base::StrCat({raw, header.first, ": ", header.second, "\r\n"});
  }
  raw += "\r\n";
  head->headers = base::MakeRefCounted<net::HttpResponseHeaders>(
      net::HttpUtil::AssembleRawHeaders(raw));
  if (response.mime_type) {
    head->mime_type = *response.mime_type;
  }
  return head;
}

void FetchDispatcher::OnResponse(
    blink::mojom::FetchAPIResponsePtr response,
    blink::mojom::ServiceWorkerFetchEventTimingPtr /*timing*/) {
  responded_ = true;
  network::mojom::URLResponseHeadPtr head = BuildResponseHead(*response);

  if (response->blob) {
    // Read the response blob into a fresh data pipe. The blob is served by
    // the worker's in-renderer blob impl; we hand the consumer to the client.
    mojo::ScopedDataPipeProducerHandle producer;
    mojo::ScopedDataPipeConsumerHandle consumer;
    MojoCreateDataPipeOptions options{
        .struct_size = sizeof(MojoCreateDataPipeOptions),
        .flags = MOJO_CREATE_DATA_PIPE_FLAG_NONE,
        .element_num_bytes = 1,
        .capacity_num_bytes = kBodyPipeCapacity,
    };
    if (mojo::CreateDataPipe(&options, producer, consumer) != MOJO_RESULT_OK) {
      delegate_->OnFetchError(net::ERR_INSUFFICIENT_RESOURCES);
      return;
    }
    blob_remote_.Bind(std::move(response->blob->blob));
    blob_remote_->ReadAll(std::move(producer), mojo::NullRemote());
    delegate_->OnFetchResponse(std::move(head), std::move(consumer));
    // We don't observe blob-read completion (no BlobReaderClient); the client
    // reads to EOF when the producer closes. Report completion now.
    delegate_->OnFetchResponseComplete(net::OK);
    return;
  }

  // No body: hand the client an empty, immediately-closed pipe.
  mojo::ScopedDataPipeProducerHandle producer;
  mojo::ScopedDataPipeConsumerHandle consumer;
  MojoCreateDataPipeOptions options{
      .struct_size = sizeof(MojoCreateDataPipeOptions),
      .flags = MOJO_CREATE_DATA_PIPE_FLAG_NONE,
      .element_num_bytes = 1,
      .capacity_num_bytes = kBodyPipeCapacity,
  };
  if (mojo::CreateDataPipe(&options, producer, consumer) != MOJO_RESULT_OK) {
    delegate_->OnFetchError(net::ERR_INSUFFICIENT_RESOURCES);
    return;
  }
  producer.reset();  // EOF immediately.
  delegate_->OnFetchResponse(std::move(head), std::move(consumer));
  delegate_->OnFetchResponseComplete(net::OK);
}

void FetchDispatcher::OnResponseStream(
    blink::mojom::FetchAPIResponsePtr response,
    blink::mojom::ServiceWorkerStreamHandlePtr body_as_stream,
    blink::mojom::ServiceWorkerFetchEventTimingPtr /*timing*/) {
  responded_ = true;
  network::mojom::URLResponseHeadPtr head = BuildResponseHead(*response);
  // The worker writes the body into body_as_stream->stream; bind its
  // completion callback so we know when to finish.
  stream_callback_receiver_.Bind(std::move(body_as_stream->callback_receiver));
  delegate_->OnFetchResponse(std::move(head),
                             std::move(body_as_stream->stream));
}

void FetchDispatcher::OnFallback(
    std::optional<network::DataElementChunkedDataPipe> /*request_body*/,
    blink::mojom::ServiceWorkerFetchEventTimingPtr /*timing*/) {
  responded_ = true;
  delegate_->OnFetchFallback();
}

void FetchDispatcher::OnCompleted() {
  delegate_->OnFetchResponseComplete(net::OK);
}

void FetchDispatcher::OnAborted() {
  delegate_->OnFetchResponseComplete(net::ERR_FAILED);
}

void FetchDispatcher::OnFetchEventFinished(
    blink::mojom::ServiceWorkerEventStatus status) {
  // If the handler responded or fell back, that path already drove the
  // delegate. A finish without a response means respondWith rejected, the
  // event was aborted, or the worker failed to start.
  if (!responded_) {
    delegate_->OnFetchError(net::ERR_FAILED);
  }
}

}  // namespace liberation
