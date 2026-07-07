// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.10d.2 verification driver. Proves that register() boots a real
// Blink service-worker JS context and evaluates the worker script in V8.
//
// Flow:
//   1. RuntimeInit() — bring the host + Blink up.
//   2. Serve a trivial worker script over loopback HTTP. 127.0.0.1 is a
//      potentially-trustworthy origin, so Blink treats it as a secure
//      context and accepts it as a service-worker script URL.
//   3. Bind a blink.mojom.ServiceWorkerContainerHost via the broker and
//      call Register (the renderer-side LocalFrameClient that would
//      normally do this doesn't exist yet — design doc open question #1).
//   4. Pump the loop until the Register callback fires.
//
// RegisterJob fails the registration if EmbeddedWorker::Start does not
// reach OnStarted, and OnStarted is only sent from
// ServiceWorkerContextClient::DidEvaluateScript. So a successful
// register() (error == kNone with a non-null registration whose `active`
// slot is set) means the worker script was fetched over the network and
// evaluated in V8. The exit code is the signal: 0 == booted.

#include <iostream>
#include <memory>
#include <optional>
#include <string>

#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "liberation/host/interface_broker.h"
#include "liberation/host/runtime_init.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "services/network/public/mojom/referrer_policy.mojom.h"
#include "third_party/blink/public/mojom/frame/policy_container.mojom.h"
#include "third_party/blink/public/mojom/loader/fetch_client_settings_object.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_container.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration_options.mojom.h"
#include "url/gurl.h"

namespace {

std::unique_ptr<net::test_server::HttpResponse> ServeScript(
    const net::test_server::HttpRequest& request) {
  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_code(net::HTTP_OK);
  response->set_content_type("text/javascript");
  response->set_content(
      "// liberation 4.10d.2 service worker boot smoke test\n"
      "self.__liberation_booted = true;\n");
  return response;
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
  server.RegisterRequestHandler(base::BindRepeating(&ServeScript));
  if (!server.Start()) {
    std::cerr << "embedded test server failed to start\n";
    return 1;
  }
  const GURL script_url = server.GetURL("/sw.js");
  const GURL scope = server.GetURL("/");
  std::cout << "serving worker script at " << script_url.spec() << "\n";

  mojo::Remote<blink::mojom::ServiceWorkerContainerHost> container;
  broker->GetInterface(mojo::GenericPendingReceiver(
      blink::mojom::ServiceWorkerContainerHost::Name_,
      container.BindNewPipeAndPassReceiver().PassPipe()));
  if (!container.is_bound()) {
    std::cerr << "container host not bound\n";
    return 1;
  }

  auto options = blink::mojom::ServiceWorkerRegistrationOptions::New();
  options->scope = scope;
  options->type = blink::mojom::ScriptType::kClassic;
  options->update_via_cache =
      blink::mojom::ServiceWorkerUpdateViaCache::kImports;

  auto fetch_client_settings = blink::mojom::FetchClientSettingsObject::New(
      []() {
        auto policies = blink::mojom::PolicyContainerPolicies::New();
        policies->referrer_policy = network::mojom::ReferrerPolicy::kDefault;
        return policies;
      }(),
      /*outgoing_referrer=*/script_url,
      blink::mojom::InsecureRequestsPolicy::kDoNotUpgrade);

  base::RunLoop run_loop;
  int result = 1;
  container->Register(
      script_url, std::move(options), std::move(fetch_client_settings),
      base::BindOnce(
          [](base::RunLoop* run_loop, int* result,
             blink::mojom::ServiceWorkerErrorType error,
             const std::optional<std::string>& error_msg,
             blink::mojom::ServiceWorkerRegistrationObjectInfoPtr
                 registration) {
            if (error == blink::mojom::ServiceWorkerErrorType::kNone &&
                registration && registration->active) {
              *result = 0;
            } else {
              std::cerr << "register failed: error="
                        << static_cast<int>(error)
                        << " msg=" << error_msg.value_or("")
                        << " has_registration=" << (registration ? 1 : 0)
                        << "\n";
            }
            run_loop->Quit();
          },
          &run_loop, &result));

  // Safety net: don't wedge the test if the boot hangs.
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, base::BindOnce(
                     [](base::RunLoop* run_loop) {
                       std::cerr << "timed out waiting for register()\n";
                       run_loop->Quit();
                     },
                     &run_loop),
      base::Seconds(30));

  run_loop.Run();

  if (result == 0) {
    std::cout << "service worker booted and evaluated its script in V8\n";
  }
  return result;
}
