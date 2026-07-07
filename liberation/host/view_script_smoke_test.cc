// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.13d blocker #3 repro/driver. Inline <script> and embedder-injected
// ExecuteScript already run (view_smoke_test). This isolates the remaining gap:
// an EXTERNAL classic <script src> whose request reaches the host factory, but
// whose execution does not settle the load event (DidFinishLoad never fires).
//
// Flow:
//   1. RuntimeInit().
//   2. Wrap the host URLLoaderFactory as a SharedURLLoaderFactory.
//   3. Serve "/app.js" over loopback (a classic script that sets
//      document.title = 'SCRIPTRAN').
//   4. Commit a static HTML document (base URL = the loopback origin) with
//      <script src="app.js"> in the head.
//   5. Assert: the script was requested, the load finished, and the script
//      executed (title changed).
//
// Exit 0 == an external classic script fetched through the host factory both
// executed and settled the load event.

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
#include "third_party/blink/public/web/web_document.h"
#include "third_party/blink/public/web/web_local_frame.h"
#include "url/gurl.h"

namespace {

std::atomic<bool> g_script_requested{false};

std::unique_ptr<net::test_server::HttpResponse> HandleRequest(
    const net::test_server::HttpRequest& request) {
  if (request.relative_url != "/app.js") {
    return nullptr;  // Let the server 404 anything else.
  }
  g_script_requested = true;
  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_code(net::HTTP_OK);
  response->set_content_type("text/javascript");
  response->set_content("document.title = 'SCRIPTRAN';\n");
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

  view.CommitStaticHtml(
      server.GetURL("/"),
      "<html><head><title>before</title>"
      "<script src=\"app.js\"></script></head>"
      "<body><h1>liberation 4.13d</h1></body></html>");

  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), base::Seconds(20));
  run_loop.Run();

  const std::string title = view.main_frame()->GetDocument().Title().Utf8();
  std::cout << "script_requested=" << g_script_requested.load()
            << " did_finish_load=" << view.frame_client().did_finish_load()
            << " title=\"" << title << "\"\n";

  if (!g_script_requested.load()) {
    std::cerr << "external <script src> was NOT fetched through the host "
                 "factory\n";
    return 1;
  }
  if (title != "SCRIPTRAN") {
    std::cerr << "external classic script did not execute (title=\"" << title
              << "\")\n";
    return 1;
  }
  if (!view.frame_client().did_finish_load()) {
    std::cerr << "external script executed but the load event did not settle\n";
    return 1;
  }
  std::cout << "external classic script fetched, executed, and settled the "
               "load event\n";
  return 0;
}
