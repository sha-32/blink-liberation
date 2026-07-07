// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.10d.4 verification driver. Proves the worker idle lifecycle:
// stop-on-idle and restart-on-event.
//
//   1. Register a worker -> it boots (V8) and activates; the version's
//      EmbeddedWorker is RUNNING.
//   2. Shorten the idle delay to zero. With no inflight events the renderer's
//      idle timer fires immediately and asks the browser to terminate
//      (RequestTermination); the browser agrees (no inflight work) and stops
//      the worker. The version observes the stop and IsRunning() goes false.
//   3. RunAfterStartWorker() — the restart-on-event entry point — transparently
//      boots a fresh worker; IsRunning() goes true again.
//
// This reaches past the renderer-facing Mojo surface (which has no notion of
// worker running-state) via GetServiceWorkerContextForTesting(), the same
// white-box style the other host smoke tests use. Exit 0 iff all three hold.

#include <iostream>
#include <memory>
#include <optional>
#include <string>

#include "base/functional/bind.h"
#include "base/memory/scoped_refptr.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "liberation/host/interface_broker.h"
#include "liberation/host/runtime_init.h"
#include "liberation/host/service_worker/service_worker_context.h"
#include "liberation/host/service_worker/service_worker_registration.h"
#include "liberation/host/service_worker/service_worker_version.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "services/network/public/mojom/referrer_policy.mojom.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/mojom/frame/policy_container.mojom.h"
#include "third_party/blink/public/mojom/loader/fetch_client_settings_object.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_container.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration_options.mojom.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace {

std::unique_ptr<net::test_server::HttpResponse> ServeScript(
    const net::test_server::HttpRequest& request) {
  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_code(net::HTTP_OK);
  response->set_content_type("text/javascript");
  response->set_content("// liberation 4.10d.4 idle smoke test\n");
  return response;
}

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
      /*outgoing_referrer=*/script_url,
      blink::mojom::InsecureRequestsPolicy::kDoNotUpgrade);

  base::RunLoop run_loop;
  bool ok = false;
  (*container)
      ->Register(
          script_url, std::move(options), std::move(fcso),
          base::BindOnce(
              [](bool* ok, base::RunLoop* run_loop,
                 blink::mojom::ServiceWorkerErrorType error,
                 const std::optional<std::string>& error_msg,
                 blink::mojom::ServiceWorkerRegistrationObjectInfoPtr reg) {
                *ok = error == blink::mojom::ServiceWorkerErrorType::kNone &&
                      reg && reg->active;
                if (!*ok) {
                  std::cerr << "register failed: error="
                            << static_cast<int>(error) << " ("
                            << error_msg.value_or("") << ")\n";
                }
                run_loop->Quit();
              },
              &ok, &run_loop));
  run_loop.Run();
  return ok;
}

}  // namespace

int main(int /*argc*/, char** /*argv*/) {
  liberation::RuntimeInit();

  liberation::InterfaceBroker* broker =
      liberation::GetInterfaceBrokerForTesting();
  liberation::ServiceWorkerContext* context =
      liberation::GetServiceWorkerContextForTesting();
  if (!broker || !context) {
    std::cerr << "no broker/context\n";
    return 1;
  }

  net::test_server::EmbeddedTestServer server;
  server.RegisterRequestHandler(base::BindRepeating(&ServeScript));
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

  const GURL script_url = server.GetURL("/sw.js");
  const GURL scope = server.GetURL("/");

  // Step 1: register -> active + running.
  if (!RegisterAndWaitActive(&container, script_url, scope)) {
    return 1;
  }

  const blink::StorageKey key =
      blink::StorageKey::CreateFirstParty(url::Origin::Create(scope));
  scoped_refptr<liberation::ServiceWorkerRegistration> registration =
      context->FindRegistrationForScope(key, scope);
  if (!registration || !registration->active_version()) {
    std::cerr << "no active version after register\n";
    return 1;
  }
  scoped_refptr<liberation::ServiceWorkerVersion> version =
      base::WrapRefCounted(registration->active_version());

  if (!version->IsRunning()) {
    std::cerr << "version not running right after activation\n";
    return 1;
  }

  // Step 2: force idle -> worker stops via the real RequestTermination path.
  {
    base::RunLoop run_loop;
    version->SetStoppedClosureForTesting(run_loop.QuitClosure());
    version->SetIdleDelay(base::Seconds(0));

    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, run_loop.QuitClosure(), base::Seconds(30));
    run_loop.Run();
  }
  if (version->IsRunning()) {
    std::cerr << "worker did not stop on idle\n";
    return 1;
  }

  // Step 3: restart-on-event boots a fresh worker.
  {
    base::RunLoop run_loop;
    bool restarted = false;
    version->RunAfterStartWorker(base::BindOnce(
        [](bool* restarted, base::RunLoop* run_loop, bool success) {
          *restarted = success;
          run_loop->Quit();
        },
        &restarted, &run_loop));

    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, run_loop.QuitClosure(), base::Seconds(30));
    run_loop.Run();

    if (!restarted || !version->IsRunning()) {
      std::cerr << "worker did not restart on event (restarted=" << restarted
                << " running=" << version->IsRunning() << ")\n";
      return 1;
    }
  }

  std::cout << "service worker stopped on idle and restarted on event\n";
  return 0;
}
