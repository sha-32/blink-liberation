// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// End-to-end check that the DOM-storage host serves real
// localStorage reads and writes via Mojo:
//
//   1. RuntimeInit() — bring up the host (incl. DomStorageHost binder).
//   2. Get the broker; bind a DomStorage pipe via DomStorageProvider.
//   3. OpenLocalStorage for an origin -> StorageArea remote.
//   4. Put("k","v")            -> success=true.
//   5. GetAll                  -> one entry, k=v.
//   6. Delete("k")             -> ack.
//   7. GetAll                  -> empty.
//   8. Exit 0 iff every step matches expectation.
//
// Builds on the 4.9a binary; 4.9c will extend with session-storage
// namespace + Clone coverage.

#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "liberation/host/interface_broker.h"
#include "liberation/host/runtime_init.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "net/cookies/site_for_cookies.h"
#include "net/storage_access_api/status.h"
#include "services/network/public/mojom/restricted_cookie_manager.mojom.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/common/tokens/tokens.h"
#include "third_party/blink/public/mojom/dom_storage/dom_storage.mojom.h"
#include "third_party/blink/public/mojom/dom_storage/session_storage_namespace.mojom.h"
#include "third_party/blink/public/mojom/dom_storage/storage_area.mojom.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace {

class StubDomStorageClient : public blink::mojom::DomStorageClient {
 public:
  StubDomStorageClient() = default;
  StubDomStorageClient(const StubDomStorageClient&) = delete;
  StubDomStorageClient& operator=(const StubDomStorageClient&) = delete;

  void ResetSessionStorageConnections() override {}
  void ResetLocalStorageConnections() override {}
};

std::vector<uint8_t> Bytes(const std::string& s) {
  return std::vector<uint8_t>(s.begin(), s.end());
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

  mojo::Remote<blink::mojom::DomStorageProvider> provider;
  broker->GetInterface(mojo::GenericPendingReceiver(
      blink::mojom::DomStorageProvider::Name_,
      provider.BindNewPipeAndPassReceiver().PassPipe()));

  mojo::Remote<blink::mojom::DomStorage> dom_storage;
  StubDomStorageClient client_impl;
  mojo::Receiver<blink::mojom::DomStorageClient> client_receiver(&client_impl);
  provider->BindDomStorage(dom_storage.BindNewPipeAndPassReceiver(),
                           client_receiver.BindNewPipeAndPassRemote());

  // Open a per-origin local-storage area.
  blink::StorageKey storage_key = blink::StorageKey::CreateFirstParty(
      url::Origin::Create(GURL("https://example.com/")));
  blink::LocalFrameToken frame_token;  // value-initialized; unused by host.
  mojo::Remote<blink::mojom::StorageArea> area;
  dom_storage->OpenLocalStorage(storage_key, frame_token,
                                area.BindNewPipeAndPassReceiver());

  // Put k=v.
  {
    base::RunLoop loop;
    bool ok = false;
    area->Put(Bytes("k"), Bytes("v"), /*client_old_value=*/std::nullopt,
              /*source=*/nullptr,
              base::BindOnce(
                  [](bool* out, base::OnceClosure quit, bool success) {
                    *out = success;
                    std::move(quit).Run();
                  },
                  &ok, loop.QuitClosure()));
    loop.Run();
    if (!ok) {
      std::cerr << "Put returned !success\n";
      return 1;
    }
  }

  // GetAll -> expect {k: v}.
  {
    base::RunLoop loop;
    std::vector<blink::mojom::KeyValuePtr> data;
    area->GetAll(/*new_observer=*/mojo::NullRemote(),
                 base::BindOnce(
                     [](std::vector<blink::mojom::KeyValuePtr>* out,
                        base::OnceClosure quit,
                        std::vector<blink::mojom::KeyValuePtr> result) {
                       *out = std::move(result);
                       std::move(quit).Run();
                     },
                     &data, loop.QuitClosure()));
    loop.Run();
    if (data.size() != 1 || data[0]->key != Bytes("k") ||
        data[0]->value != Bytes("v")) {
      std::cerr << "GetAll after Put: unexpected snapshot (size="
                << data.size() << ")\n";
      return 1;
    }
  }

  // Delete k.
  {
    base::RunLoop loop;
    area->Delete(Bytes("k"), /*client_old_value=*/std::nullopt,
                 /*source=*/nullptr, loop.QuitClosure());
    loop.Run();
  }

  // GetAll -> expect empty.
  {
    base::RunLoop loop;
    std::vector<blink::mojom::KeyValuePtr> data;
    area->GetAll(/*new_observer=*/mojo::NullRemote(),
                 base::BindOnce(
                     [](std::vector<blink::mojom::KeyValuePtr>* out,
                        base::OnceClosure quit,
                        std::vector<blink::mojom::KeyValuePtr> result) {
                       *out = std::move(result);
                       std::move(quit).Run();
                     },
                     &data, loop.QuitClosure()));
    loop.Run();
    if (!data.empty()) {
      std::cerr << "GetAll after Delete: expected empty, got size="
                << data.size() << "\n";
      return 1;
    }
  }

  // ---- Session storage namespace + Clone --------------------------------

  // Bind namespace "ns1", open an area for the same origin, put k=v,
  // then clone "ns1" into "ns2" and verify "ns2" sees the value.
  mojo::Remote<blink::mojom::SessionStorageNamespace> ns1;
  dom_storage->BindSessionStorageNamespace(
      "ns1", ns1.BindNewPipeAndPassReceiver());

  mojo::Remote<blink::mojom::StorageArea> ns1_area;
  dom_storage->BindSessionStorageArea(storage_key, frame_token, "ns1",
                                      ns1_area.BindNewPipeAndPassReceiver());

  {
    base::RunLoop loop;
    bool ok = false;
    ns1_area->Put(Bytes("sk"), Bytes("sv"),
                  /*client_old_value=*/std::nullopt, /*source=*/nullptr,
                  base::BindOnce(
                      [](bool* out, base::OnceClosure quit, bool success) {
                        *out = success;
                        std::move(quit).Run();
                      },
                      &ok, loop.QuitClosure()));
    loop.Run();
    if (!ok) {
      std::cerr << "session Put returned !success\n";
      return 1;
    }
  }

  // Clone ns1 -> ns2; wait until the host has dispatched it.
  ns1->Clone("ns2");
  ns1.FlushForTesting();

  // Open the same-origin area in ns2; expect a snapshot of ns1's data.
  mojo::Remote<blink::mojom::StorageArea> ns2_area;
  dom_storage->BindSessionStorageArea(storage_key, frame_token, "ns2",
                                      ns2_area.BindNewPipeAndPassReceiver());
  {
    base::RunLoop loop;
    std::vector<blink::mojom::KeyValuePtr> data;
    ns2_area->GetAll(/*new_observer=*/mojo::NullRemote(),
                     base::BindOnce(
                         [](std::vector<blink::mojom::KeyValuePtr>* out,
                            base::OnceClosure quit,
                            std::vector<blink::mojom::KeyValuePtr> result) {
                           *out = std::move(result);
                           std::move(quit).Run();
                         },
                         &data, loop.QuitClosure()));
    loop.Run();
    if (data.size() != 1 || data[0]->key != Bytes("sk") ||
        data[0]->value != Bytes("sv")) {
      std::cerr << "ns2 GetAll after Clone: unexpected snapshot (size="
                << data.size() << ")\n";
      return 1;
    }
  }

  // After Clone, mutating ns2 must NOT echo back into ns1 — the two
  // namespaces are independent forks.
  {
    base::RunLoop loop;
    ns2_area->Delete(Bytes("sk"), /*client_old_value=*/std::nullopt,
                     /*source=*/nullptr, loop.QuitClosure());
    loop.Run();
  }
  {
    base::RunLoop loop;
    std::vector<blink::mojom::KeyValuePtr> data;
    ns1_area->GetAll(/*new_observer=*/mojo::NullRemote(),
                     base::BindOnce(
                         [](std::vector<blink::mojom::KeyValuePtr>* out,
                            base::OnceClosure quit,
                            std::vector<blink::mojom::KeyValuePtr> result) {
                           *out = std::move(result);
                           std::move(quit).Run();
                         },
                         &data, loop.QuitClosure()));
    loop.Run();
    if (data.size() != 1 || data[0]->key != Bytes("sk")) {
      std::cerr << "ns1 GetAll post-divergence: source namespace was "
                   "mutated by ns2 Delete (size="
                << data.size() << ")\n";
      return 1;
    }
  }

  // ---- Cookies: document.cookie roundtrip via RestrictedCookieManager ---

  mojo::Remote<network::mojom::RestrictedCookieManager> rcm;
  broker->GetInterface(mojo::GenericPendingReceiver(
      network::mojom::RestrictedCookieManager::Name_,
      rcm.BindNewPipeAndPassReceiver().PassPipe()));

  GURL cookie_url("https://example.com/");
  net::SiteForCookies sfc = net::SiteForCookies::FromUrl(cookie_url);
  url::Origin top_frame_origin = url::Origin::Create(cookie_url);

  // SetCookieFromString("name=value").
  {
    base::RunLoop loop;
    rcm->SetCookieFromString(
        cookie_url, sfc, top_frame_origin,
        net::StorageAccessApiStatus::kNone,
        /*get_version_shared_memory=*/false,
        /*is_ad_tagged=*/false, /*apply_devtools_overrides=*/false,
        "name=value",
        base::BindOnce(
            [](base::OnceClosure quit,
               network::mojom::CookiesResponsePtr /*response*/) {
              std::move(quit).Run();
            },
            loop.QuitClosure()));
    loop.Run();
  }

  // GetCookiesString -> expect "name=value".
  {
    base::RunLoop loop;
    std::string got;
    rcm->GetCookiesString(
        cookie_url, sfc, top_frame_origin,
        net::StorageAccessApiStatus::kNone,
        /*get_version_shared_memory=*/false,
        /*is_ad_tagged=*/false, /*apply_devtools_overrides=*/false,
        /*force_disable_third_party_cookies=*/false,
        base::BindOnce(
            [](std::string* out, base::OnceClosure quit,
               uint64_t /*version*/,
               base::ReadOnlySharedMemoryRegion /*region*/,
               const std::string& cookies) {
              *out = cookies;
              std::move(quit).Run();
            },
            &got, loop.QuitClosure()));
    loop.Run();
    if (got != "name=value") {
      std::cerr << "GetCookiesString returned \"" << got
                << "\", expected \"name=value\"\n";
      return 1;
    }
  }

  std::cerr << "local + session storage + cookies ok\n";
  return 0;
}
