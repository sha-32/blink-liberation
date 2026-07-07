// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.13b verification driver. Proves the renderer-side loader is wired to
// the host's network stack: a document's subresource is fetched by Blink
// through liberation::View's LocalFrameClient -> the host
// network::mojom::URLLoaderFactory -> //net -> a loopback server.
//
// Flow:
//   1. RuntimeInit().
//   2. Wrap the host URLLoaderFactory (bound via the broker) as a
//      SharedURLLoaderFactory and hand it to the View.
//   3. Serve "/app.js" over loopback (recording when it's requested).
//   4. Commit a static HTML document (base URL = the loopback origin) that
//      references "app.css" via <link rel=stylesheet>. Blink parses it,
//      resolves the relative URL against the document origin, and fetches the
//      (render-blocking) stylesheet through the host factory.
//   5. Assert the server received the subresource request and DidFinishLoad
//      fired.
//
// Exit 0 == Blink fetched a real http subresource through the host factory and
// the load completed. A stylesheet is used (not <script src>): the fetch +
// response-completion path is what 4.13b verifies, and a stylesheet exercises
// it without depending on external-script *execution*, which currently does not
// settle the load event (a known gap to chase in 4.13c/d — likely the
// per-frame V8 main-world execution path).

#include <atomic>
#include <iostream>
#include <memory>
#include <string>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/memory/scoped_refptr.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "liberation/host/interface_broker.h"
#include "liberation/host/runtime_init.h"
#include "liberation/host/view/view.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/wrapper_shared_url_loader_factory.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "url/gurl.h"

namespace {

std::atomic<bool> g_subresource_requested{false};

std::unique_ptr<net::test_server::HttpResponse> HandleRequest(
    const net::test_server::HttpRequest& request) {
  if (request.relative_url != "/app.css") {
    return nullptr;  // Let the server 404 anything else.
  }
  g_subresource_requested = true;
  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_code(net::HTTP_OK);
  response->set_content_type("text/css");
  response->set_content("body { color: rebeccapurple; }\n");
  return response;
}

}  // namespace

int main(int argc, char** argv) {
  base::CommandLine::Init(argc, argv);
  liberation::RuntimeInit();

  liberation::InterfaceBroker* broker =
      liberation::GetInterfaceBrokerForTesting();
  if (!broker) {
    std::cerr << "no broker\n";
    return 1;
  }

  // Wrap the host's URLLoaderFactory (bound via the broker) as the
  // SharedURLLoaderFactory Blink's loader expects.
  mojo::PendingRemote<network::mojom::URLLoaderFactory> factory_remote;
  broker->GetInterface(mojo::GenericPendingReceiver(
      network::mojom::URLLoaderFactory::Name_,
      factory_remote.InitWithNewPipeAndPassReceiver().PassPipe()));
  scoped_refptr<network::SharedURLLoaderFactory> shared_factory =
      base::MakeRefCounted<network::WrapperSharedURLLoaderFactory>(
          std::move(factory_remote));

  net::test_server::EmbeddedTestServer server;
  server.RegisterRequestHandler(base::BindRepeating(&HandleRequest));
  if (!server.Start()) {
    std::cerr << "embedded test server failed to start\n";
    return 1;
  }

  liberation::View view;
  view.SetURLLoaderFactory(shared_factory);

  base::RunLoop run_loop;
  view.frame_client().set_load_closure(run_loop.QuitClosure());

  // The document's base URL is the loopback origin, so "app.js" resolves to
  // server/app.js and is fetched through the host factory.
  view.CommitStaticHtml(
      server.GetURL("/"),
      "<html><head><link rel=\"stylesheet\" href=\"app.css\"></head>"
      "<body><h1>liberation 4.13b</h1></body></html>");

  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), base::Seconds(20));
  run_loop.Run();

  if (!g_subresource_requested.load()) {
    std::cerr << "subresource was NOT fetched through the host factory\n";
    return 1;
  }
  if (!view.frame_client().did_finish_load()) {
    std::cerr << "document did not finish loading\n";
    return 1;
  }
  std::cout << "subresource fetched through the host URLLoaderFactory; "
               "DidFinishLoad fired\n";
  return 0;
}
