// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// End-to-end check that the URL-loader binder wired via the
// InterfaceBroker actually serves a fetch:
//
//   1. RuntimeInit() — bring up the host (incl. URLLoaderFactory binder).
//   2. Get the broker; ask it for a network.mojom.URLLoaderFactory.
//   3. CreateLoaderAndStart with a data: URL.
//   4. Run the event loop until OnComplete fires.
//   5. Exit 0 iff the load completed with net::OK.
//
// data: URLs cover the broker -> factory -> loader -> URLRequest
// dispatch chain without depending on the network. If this binary
// returns 0, every Mojo seam from broker through URLLoaderClient is
// proven working.

#include <iostream>
#include <optional>
#include <utility>

#include "base/run_loop.h"
#include "liberation/host/interface_broker.h"
#include "liberation/host/runtime_init.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/system/data_pipe.h"
#include "net/base/net_errors.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/mojom/url_loader.mojom.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "url/gurl.h"

namespace {

class TestClient : public network::mojom::URLLoaderClient {
 public:
  TestClient() = default;
  TestClient(const TestClient&) = delete;
  TestClient& operator=(const TestClient&) = delete;

  mojo::PendingRemote<network::mojom::URLLoaderClient>
  BindNewPipeAndPassRemote() {
    return receiver_.BindNewPipeAndPassRemote();
  }

  void Wait() { run_loop_.Run(); }
  int net_error() const { return net_error_; }

  // network::mojom::URLLoaderClient.
  void OnReceiveEarlyHints(network::mojom::EarlyHintsPtr) override {}
  void OnReceiveResponse(
      network::mojom::URLResponseHeadPtr,
      mojo::ScopedDataPipeConsumerHandle body,
      std::optional<mojo_base::BigBuffer>) override {
    body_ = std::move(body);
  }
  void OnReceiveRedirect(const net::RedirectInfo&,
                         network::mojom::URLResponseHeadPtr) override {}
  void OnUploadProgress(int64_t,
                        int64_t,
                        OnUploadProgressCallback ack) override {
    std::move(ack).Run();
  }
  void OnTransferSizeUpdated(int32_t) override {}
  void OnComplete(const network::URLLoaderCompletionStatus& status) override {
    net_error_ = status.error_code;
    run_loop_.Quit();
  }

 private:
  mojo::Receiver<network::mojom::URLLoaderClient> receiver_{this};
  mojo::ScopedDataPipeConsumerHandle body_;
  int net_error_ = net::ERR_FAILED;
  base::RunLoop run_loop_;
};

}  // namespace

int main(int /*argc*/, char** /*argv*/) {
  liberation::RuntimeInit();

  liberation::InterfaceBroker* broker =
      liberation::GetInterfaceBrokerForTesting();
  if (!broker) {
    std::cerr << "no broker\n";
    return 1;
  }

  // Ask the broker for a URLLoaderFactory.
  mojo::Remote<network::mojom::URLLoaderFactory> factory;
  broker->GetInterface(mojo::GenericPendingReceiver(
      network::mojom::URLLoaderFactory::Name_,
      factory.BindNewPipeAndPassReceiver().PassPipe()));
  if (!factory.is_bound()) {
    std::cerr << "factory remote not bound\n";
    return 1;
  }

  // Fire a fetch.
  TestClient client;
  network::ResourceRequest request;
  request.url = GURL("data:text/plain,hello-from-liberation");
  request.method = "GET";

  mojo::Remote<network::mojom::URLLoader> loader;
  factory->CreateLoaderAndStart(
      loader.BindNewPipeAndPassReceiver(),
      /*request_id=*/0, /*options=*/0, request,
      client.BindNewPipeAndPassRemote(),
      net::MutableNetworkTrafficAnnotationTag(MISSING_TRAFFIC_ANNOTATION));

  client.Wait();

  std::cerr << "fetch result: net_error=" << client.net_error() << "\n";
  return client.net_error() == net::OK ? 0 : 1;
}
