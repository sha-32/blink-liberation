// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.10d.3 verification driver. Proves that install/activate events are
// dispatched into the *running* worker and that the promise passed to
// event.waitUntil() is observed before the registration transitions.
//
// Two registrations, each driving a real worker boot (V8) + event dispatch:
//
//   1. /ok-sw.js  — install & activate handlers each call
//      event.waitUntil(Promise.resolve()). register() must succeed with a
//      non-null active worker. Exercises the resolve path.
//
//   2. /reject-sw.js — the install handler calls
//      event.waitUntil(Promise.reject(...)). register() must FAIL with
//      kInstall. This is the load-bearing check: a synthesized "install
//      succeeded" (the 4.10c/4.10d.2 placeholder) could never turn a JS
//      promise rejection into a kInstall error, so a kInstall result proves
//      the event really reached the worker and its waitUntil was observed.
//
// Exit code 0 iff both expectations hold. As with the other service-worker
// drivers, the script is served over loopback HTTP (a secure context) and
// register() is driven directly through a broker-bound ContainerHost (the
// renderer-side LocalFrameClient adapter doesn't exist yet).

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

constexpr char kOkScript[] =
    "self.addEventListener('install', e => e.waitUntil(Promise.resolve()));\n"
    "self.addEventListener('activate', e => e.waitUntil(Promise.resolve()));\n";

constexpr char kRejectScript[] =
    "self.addEventListener('install', e =>\n"
    "    e.waitUntil(Promise.reject(new Error('install rejected on purpose'))));"
    "\n";

std::unique_ptr<net::test_server::HttpResponse> ServeScripts(
    const net::test_server::HttpRequest& request) {
  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_code(net::HTTP_OK);
  response->set_content_type("text/javascript");
  if (request.relative_url == "/ok-sw.js") {
    response->set_content(kOkScript);
  } else if (request.relative_url == "/reject-sw.js") {
    response->set_content(kRejectScript);
  } else {
    response->set_content("// unexpected request\n");
  }
  return response;
}

blink::mojom::FetchClientSettingsObjectPtr MakeFetchClientSettings(
    const GURL& script_url) {
  return blink::mojom::FetchClientSettingsObject::New(
      []() {
        auto policies = blink::mojom::PolicyContainerPolicies::New();
        policies->referrer_policy = network::mojom::ReferrerPolicy::kDefault;
        return policies;
      }(),
      /*outgoing_referrer=*/script_url,
      blink::mojom::InsecureRequestsPolicy::kDoNotUpgrade);
}

blink::mojom::ServiceWorkerRegistrationOptionsPtr MakeOptions(
    const GURL& scope) {
  auto options = blink::mojom::ServiceWorkerRegistrationOptions::New();
  options->scope = scope;
  options->type = blink::mojom::ScriptType::kClassic;
  options->update_via_cache =
      blink::mojom::ServiceWorkerUpdateViaCache::kImports;
  return options;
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
  server.RegisterRequestHandler(base::BindRepeating(&ServeScripts));
  if (!server.Start()) {
    std::cerr << "embedded test server failed to start\n";
    return 1;
  }

  mojo::Remote<blink::mojom::ServiceWorkerContainerHost> container;
  broker->GetInterface(mojo::GenericPendingReceiver(
      blink::mojom::ServiceWorkerContainerHost::Name_,
      container.BindNewPipeAndPassReceiver().PassPipe()));
  if (!container.is_bound()) {
    std::cerr << "container host not bound\n";
    return 1;
  }

  const GURL ok_script = server.GetURL("/ok-sw.js");
  const GURL ok_scope = server.GetURL("/ok/");
  const GURL reject_script = server.GetURL("/reject-sw.js");
  const GURL reject_scope = server.GetURL("/reject/");

  base::RunLoop run_loop;
  bool ok_passed = false;
  bool reject_passed = false;

  // Step 2 (chained): register the rejecting worker; expect kInstall.
  auto register_reject = base::BindOnce(
      [](mojo::Remote<blink::mojom::ServiceWorkerContainerHost>* container,
         const GURL& script, const GURL& scope, bool* reject_passed,
         base::RunLoop* run_loop) {
        (*container)
            ->Register(
                script, MakeOptions(scope), MakeFetchClientSettings(script),
                base::BindOnce(
                    [](bool* reject_passed, base::RunLoop* run_loop,
                       blink::mojom::ServiceWorkerErrorType error,
                       const std::optional<std::string>& error_msg,
                       blink::mojom::ServiceWorkerRegistrationObjectInfoPtr
                           registration) {
                      // A rejected install waitUntil must surface as
                      // kInstall, not success.
                      *reject_passed =
                          error ==
                          blink::mojom::ServiceWorkerErrorType::kInstall;
                      if (!*reject_passed) {
                        std::cerr << "reject case: expected kInstall, got "
                                  << static_cast<int>(error) << " ("
                                  << error_msg.value_or("") << ")\n";
                      }
                      run_loop->Quit();
                    },
                    reject_passed, run_loop));
      },
      &container, reject_script, reject_scope, &reject_passed, &run_loop);

  // Step 1: register the resolving worker; expect success + active.
  container->Register(
      ok_script, MakeOptions(ok_scope), MakeFetchClientSettings(ok_script),
      base::BindOnce(
          [](bool* ok_passed, base::OnceClosure next,
             blink::mojom::ServiceWorkerErrorType error,
             const std::optional<std::string>& error_msg,
             blink::mojom::ServiceWorkerRegistrationObjectInfoPtr
                 registration) {
            *ok_passed =
                error == blink::mojom::ServiceWorkerErrorType::kNone &&
                registration && registration->active;
            if (!*ok_passed) {
              std::cerr << "ok case: expected success+active, got error="
                        << static_cast<int>(error) << " ("
                        << error_msg.value_or("") << ") has_active="
                        << (registration && registration->active ? 1 : 0)
                        << "\n";
            }
            std::move(next).Run();
          },
          &ok_passed, std::move(register_reject)));

  // Safety net so a hung dispatch doesn't wedge the test.
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, base::BindOnce(
                     [](base::RunLoop* run_loop) {
                       std::cerr << "timed out waiting for register()\n";
                       run_loop->Quit();
                     },
                     &run_loop),
      base::Seconds(60));

  run_loop.Run();

  if (ok_passed && reject_passed) {
    std::cout << "install/activate events dispatched; waitUntil "
                 "resolve+reject both observed\n";
    return 0;
  }
  return 1;
}
