// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.10f capstone driver — the end-to-end service-worker demonstration.
//
// The four focused 4.10 drivers each isolate one failure mode (V8 boot,
// install/activate waitUntil, idle lifecycle, fetch intercept-vs-fallthrough).
// This driver wires the *whole* lifecycle together in a single worker, the way
// a real page would experience it, and — unlike service_worker_fetch_smoke_test
// (4.10e), whose install handler is a trivial Promise.resolve() — makes the
// install handler do real work whose effect the fetch then observes:
//
//   1. RuntimeInit + an EmbeddedTestServer (loopback HTTP = secure context).
//   2. Register a SW whose install handler runs real async work gated by
//      `event.waitUntil(...)` — it awaits a deferral, then computes a token and
//      stores it in the worker's global scope.
//   3. RegisterAndWaitActive() returns only once the version is ACTIVATED,
//      which can only happen after the install promise settles — so the token
//      exists by the time the worker is active.
//   4. Issue a controlled fetch through the broker's (consulting)
//      URLLoaderFactory; the same worker's fetch handler respondWith()s the
//      install-computed token via a ReadableStream (the stream path needs no
//      blob system).
//   5. Assert the response body is the install-computed token — not the
//      "install never ran" fallback and not the server's network body. A match
//      proves: install ran real async work, waitUntil gated activation, the
//      same running worker served the fetch (its global scope persisted), and
//      respondWith was proxied back through the loader.
//   6. Exit 0.
//
// (We deliberately keep install-time work *in-process*: a worker's own runtime
// fetch() inside waitUntil does not settle in v1 — see the design doc's known
// gaps — so "real work" here is async computation, not network I/O.)

#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "liberation/host/interface_broker.h"
#include "liberation/host/runtime_init.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/system/data_pipe.h"
#include "mojo/public/cpp/system/simple_watcher.h"
#include "net/base/net_errors.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/mojom/referrer_policy.mojom.h"
#include "services/network/public/mojom/url_loader.mojom.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "third_party/blink/public/mojom/frame/policy_container.mojom.h"
#include "third_party/blink/public/mojom/loader/fetch_client_settings_object.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_container.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration_options.mojom.h"
#include "url/gurl.h"

namespace {

// The token the install handler computes and stores; the fetch handler serves
// it. The C++ side asserts the fetched body equals this exact string.
constexpr char kInstalledToken[] = "CAPSTONE-INSTALLED-OK";
// What the server returns for non-/sw.js paths. The intercepted fetch must
// never reach the network, so a matching server body would prove a miss.
constexpr char kServerBody[] = "FROM-NETWORK-SHOULD-NOT-APPEAR";

// install: real async work (await a deferral, then compute + store a token)
// gated by waitUntil. fetch: serve the install-computed token for /page via a
// ReadableStream (stream path, no blob system needed). If install never ran,
// `self.__installToken` is undefined and the handler serves a distinct marker.
constexpr char kScript[] =
    "self.__installToken = null;\n"
    "self.addEventListener('install', e => {\n"
    "  e.waitUntil((async () => {\n"
    "    await new Promise(r => setTimeout(r, 0));\n"
    "    self.__installToken = 'CAPSTONE-INSTALLED-OK';\n"
    "  })());\n"
    "});\n"
    "self.addEventListener('activate', e => e.waitUntil(Promise.resolve()));\n"
    "self.addEventListener('fetch', e => {\n"
    "  const url = new URL(e.request.url);\n"
    "  if (url.pathname === '/page') {\n"
    "    const value = self.__installToken || 'INSTALL-DID-NOT-RUN';\n"
    "    const body = new ReadableStream({\n"
    "      start(c) {\n"
    "        c.enqueue(new TextEncoder().encode(value));\n"
    "        c.close();\n"
    "      }\n"
    "    });\n"
    "    e.respondWith(new Response(body, {status: 200,\n"
    "        headers: {'Content-Type': 'text/plain'}}));\n"
    "  }\n"
    "  // Other paths: no respondWith -> fall through to the network.\n"
    "});\n";

std::unique_ptr<net::test_server::HttpResponse> ServeContent(
    const net::test_server::HttpRequest& request) {
  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_code(net::HTTP_OK);
  if (request.relative_url == "/sw.js") {
    response->set_content_type("text/javascript");
    response->set_content(kScript);
  } else {
    // The intercepted request must never reach here; serve a distinct body so
    // a network load would be detectable.
    response->set_content_type("text/plain");
    response->set_content(kServerBody);
  }
  return response;
}

// URLLoaderClient that drains the response body into a string.
class BodyClient : public network::mojom::URLLoaderClient {
 public:
  mojo::PendingRemote<network::mojom::URLLoaderClient> Bind() {
    return receiver_.BindNewPipeAndPassRemote();
  }
  void Wait() { run_loop_.Run(); }
  int net_error() const { return net_error_; }
  const std::string& body() const { return body_; }

  void OnReceiveEarlyHints(network::mojom::EarlyHintsPtr) override {}
  void OnReceiveResponse(network::mojom::URLResponseHeadPtr,
                         mojo::ScopedDataPipeConsumerHandle body,
                         std::optional<mojo_base::BigBuffer>) override {
    body_handle_ = std::move(body);
    watcher_ = std::make_unique<mojo::SimpleWatcher>(
        FROM_HERE, mojo::SimpleWatcher::ArmingPolicy::AUTOMATIC,
        base::SingleThreadTaskRunner::GetCurrentDefault());
    watcher_->Watch(
        body_handle_.get(),
        MOJO_HANDLE_SIGNAL_READABLE | MOJO_HANDLE_SIGNAL_PEER_CLOSED,
        MOJO_TRIGGER_CONDITION_SIGNALS_SATISFIED,
        base::BindRepeating(&BodyClient::OnBodyReadable,
                            base::Unretained(this)));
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
    complete_ = true;
    MaybeQuit();
  }

 private:
  void OnBodyReadable(MojoResult result, const mojo::HandleSignalsState&) {
    if (result != MOJO_RESULT_OK) {
      body_done_ = true;
      MaybeQuit();
      return;
    }
    for (;;) {
      char buffer[4096];
      size_t read = sizeof(buffer);
      MojoResult r = body_handle_->ReadData(
          MOJO_READ_DATA_FLAG_NONE, base::as_writable_byte_span(buffer), read);
      if (r == MOJO_RESULT_OK) {
        body_.append(buffer, read);
        continue;
      }
      if (r == MOJO_RESULT_SHOULD_WAIT) {
        return;
      }
      // FAILED_PRECONDITION: producer closed, no more data.
      body_done_ = true;
      MaybeQuit();
      return;
    }
  }

  void MaybeQuit() {
    if (complete_ && body_done_) {
      run_loop_.Quit();
    }
  }

  mojo::Receiver<network::mojom::URLLoaderClient> receiver_{this};
  mojo::ScopedDataPipeConsumerHandle body_handle_;
  std::unique_ptr<mojo::SimpleWatcher> watcher_;
  std::string body_;
  int net_error_ = net::ERR_FAILED;
  bool complete_ = false;
  bool body_done_ = false;
  base::RunLoop run_loop_;
};

bool RegisterAndWaitActive(
    mojo::Remote<blink::mojom::ServiceWorkerContainerHost>* container,
    const GURL& script_url,
    const GURL& scope) {
  auto options = blink::mojom::ServiceWorkerRegistrationOptions::New();
  options->scope = scope;
  options->type = blink::mojom::ScriptType::kClassic;
  options->update_via_cache =
      blink::mojom::ServiceWorkerUpdateViaCache::kImports;
  auto fcso = blink::mojom::FetchClientSettingsObject::New(
      []() {
        auto policies = blink::mojom::PolicyContainerPolicies::New();
        policies->referrer_policy = network::mojom::ReferrerPolicy::kDefault;
        return policies;
      }(),
      script_url, blink::mojom::InsecureRequestsPolicy::kDoNotUpgrade);

  base::RunLoop run_loop;
  bool ok = false;
  (*container)
      ->Register(
          script_url, std::move(options), std::move(fcso),
          base::BindOnce(
              [](bool* ok, base::RunLoop* run_loop,
                 blink::mojom::ServiceWorkerErrorType error,
                 const std::optional<std::string>&,
                 blink::mojom::ServiceWorkerRegistrationObjectInfoPtr reg) {
                *ok = error == blink::mojom::ServiceWorkerErrorType::kNone &&
                      reg && reg->active;
                run_loop->Quit();
              },
              &ok, &run_loop));
  run_loop.Run();
  return ok;
}

struct FetchResult {
  int net_error = net::ERR_FAILED;
  std::string body;
};

FetchResult FetchUrl(network::mojom::URLLoaderFactory* factory,
                     const GURL& url) {
  BodyClient client;
  network::ResourceRequest request;
  request.url = url;
  request.method = "GET";
  mojo::Remote<network::mojom::URLLoader> loader;
  factory->CreateLoaderAndStart(
      loader.BindNewPipeAndPassReceiver(), /*request_id=*/0, /*options=*/0,
      request, client.Bind(),
      net::MutableNetworkTrafficAnnotationTag(MISSING_TRAFFIC_ANNOTATION));
  client.Wait();
  return {client.net_error(), client.body()};
}

}  // namespace

int main(int /*argc*/, char** /*argv*/) {
  liberation::RuntimeInit();

  liberation::InterfaceBroker* broker =
      liberation::GetInterfaceBrokerForTesting();
  if (!broker) {
    std::cerr << "no broker\n";
    return 1;
  }

  net::test_server::EmbeddedTestServer server;
  server.RegisterRequestHandler(base::BindRepeating(&ServeContent));
  if (!server.Start()) {
    std::cerr << "embedded test server failed to start\n";
    return 1;
  }

  mojo::Remote<blink::mojom::ServiceWorkerContainerHost> container;
  broker->GetInterface(mojo::GenericPendingReceiver(
      blink::mojom::ServiceWorkerContainerHost::Name_,
      container.BindNewPipeAndPassReceiver().PassPipe()));

  // Register + drive the full lifecycle: install (real async work via
  // waitUntil) -> activate -> ACTIVATED. Returns only once `active` is set.
  if (!RegisterAndWaitActive(&container, server.GetURL("/sw.js"),
                             server.GetURL("/"))) {
    std::cerr << "register failed / no active worker\n";
    return 1;
  }

  // Fetch a controlled URL under scope through the broker's (consulting)
  // factory; the same running worker's fetch handler serves the token its
  // install handler computed.
  mojo::Remote<network::mojom::URLLoaderFactory> factory;
  broker->GetInterface(mojo::GenericPendingReceiver(
      network::mojom::URLLoaderFactory::Name_,
      factory.BindNewPipeAndPassReceiver().PassPipe()));

  FetchResult page = FetchUrl(factory.get(), server.GetURL("/page"));
  if (page.net_error != net::OK || page.body != kInstalledToken) {
    std::cerr << "capstone failed: net_error=" << page.net_error << " body=\""
              << page.body << "\" (wanted the install-computed token \""
              << kInstalledToken << "\")\n";
    return 1;
  }

  std::cout << "service worker capstone: install ran real async work, version "
            << "ACTIVATED, and the controlled fetch served the install-computed "
            << "token (\"" << page.body << "\")\n";
  return 0;
}
