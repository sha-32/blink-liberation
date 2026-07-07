// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_FETCH_DISPATCHER_H_
#define LIBERATION_HOST_FETCH_DISPATCHER_H_

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/system/data_pipe.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "third_party/blink/public/mojom/blob/blob.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_event_status.mojom-shared.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_fetch_response_callback.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_stream_handle.mojom.h"

namespace liberation {

class ServiceWorkerVersion;

// Dispatches a single FetchEvent into a controller service worker and
// translates the worker's reply into loader-friendly callbacks (Phase
// 4.10e). It implements blink.mojom.ServiceWorkerFetchResponseCallback (the
// worker's respondWith/fallback target) and ServiceWorkerStreamCallback (for
// streamed response bodies).
//
// Outcome (exactly one of OnFetchResponse/OnFetchFallback/OnFetchError, then
// — for a response — OnFetchResponseComplete once the body finishes) is
// reported to the Delegate, which owns this object.
//
// Lives on the engine main thread alongside the EmbeddedWorker; the worker's
// reply arrives on this sequence.
class FetchDispatcher : public blink::mojom::ServiceWorkerFetchResponseCallback,
                        public blink::mojom::ServiceWorkerStreamCallback {
 public:
  class Delegate {
   public:
    virtual ~Delegate() = default;
    // The worker provided a response (respondWith). `body` is the response
    // body data pipe; it may be an invalid handle for an empty body.
    virtual void OnFetchResponse(network::mojom::URLResponseHeadPtr head,
                                 mojo::ScopedDataPipeConsumerHandle body) = 0;
    // The streamed/blob response body finished. `net_error` is net::OK or an
    // error code. Always preceded by OnFetchResponse.
    virtual void OnFetchResponseComplete(int net_error) = 0;
    // The worker declined to respond — fall back to the network.
    virtual void OnFetchFallback() = 0;
    // The fetch event failed (worker didn't start, or respondWith rejected).
    virtual void OnFetchError(int net_error) = 0;
  };

  FetchDispatcher(const network::ResourceRequest& request,
                  scoped_refptr<ServiceWorkerVersion> version,
                  Delegate* delegate);

  FetchDispatcher(const FetchDispatcher&) = delete;
  FetchDispatcher& operator=(const FetchDispatcher&) = delete;

  ~FetchDispatcher() override;

  // Builds the FetchEvent params and dispatches into the worker.
  void Start();

 private:
  // blink::mojom::ServiceWorkerFetchResponseCallback:
  void OnResponse(blink::mojom::FetchAPIResponsePtr response,
                  blink::mojom::ServiceWorkerFetchEventTimingPtr timing) override;
  void OnResponseStream(
      blink::mojom::FetchAPIResponsePtr response,
      blink::mojom::ServiceWorkerStreamHandlePtr body_as_stream,
      blink::mojom::ServiceWorkerFetchEventTimingPtr timing) override;
  void OnFallback(
      std::optional<network::DataElementChunkedDataPipe> request_body,
      blink::mojom::ServiceWorkerFetchEventTimingPtr timing) override;

  // blink::mojom::ServiceWorkerStreamCallback:
  void OnCompleted() override;
  void OnAborted() override;

  // Reply to the DispatchFetchEventForMainResource call.
  void OnFetchEventFinished(blink::mojom::ServiceWorkerEventStatus status);

  // Builds a URLResponseHead from the worker's FetchAPIResponse.
  network::mojom::URLResponseHeadPtr BuildResponseHead(
      const blink::mojom::FetchAPIResponse& response);

  const network::ResourceRequest request_;
  const scoped_refptr<ServiceWorkerVersion> version_;
  const raw_ptr<Delegate> delegate_;

  mojo::Receiver<blink::mojom::ServiceWorkerFetchResponseCallback>
      response_callback_receiver_{this};
  mojo::Receiver<blink::mojom::ServiceWorkerStreamCallback>
      stream_callback_receiver_{this};

  // Kept alive while a blob response body is being read.
  mojo::Remote<blink::mojom::Blob> blob_remote_;

  // True once a response/fallback has been reported to the delegate.
  bool responded_ = false;

  base::WeakPtrFactory<FetchDispatcher> weak_factory_{this};
};

}  // namespace liberation

#endif  // LIBERATION_HOST_FETCH_DISPATCHER_H_
