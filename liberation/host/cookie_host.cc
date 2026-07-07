// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/cookie_host.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/memory/read_only_shared_memory_region.h"
#include "base/time/time.h"
#include "net/cookies/canonical_cookie.h"
#include "net/cookies/cookie_access_result.h"
#include "net/cookies/cookie_inclusion_status.h"
#include "net/cookies/cookie_options.h"
#include "net/cookies/cookie_partition_key_collection.h"
#include "net/cookies/cookie_store.h"
#include "services/network/public/mojom/restricted_cookie_manager.mojom.h"

namespace liberation {

namespace {

// v1 lives in a single-process trusted environment: there is one
// Blink, no untrusted renderer, no SameSite-context attacker. Build
// the most permissive read/write options so document.cookie behaves
// like a top-frame same-site access — matching what the web expects
// from blink-shell.
net::CookieOptions MakePermissiveOptions() {
  net::CookieOptions options;
  options.set_include_httponly();
  options.set_same_site_cookie_context(
      net::CookieOptions::SameSiteCookieContext::MakeInclusive());
  return options;
}

}  // namespace

CookieHost::CookieHost(net::CookieStore* cookie_store)
    : cookie_store_(cookie_store) {}

CookieHost::~CookieHost() = default;

void CookieHost::BindReceiver(
    mojo::PendingReceiver<network::mojom::RestrictedCookieManager> receiver) {
  receivers_.Add(this, std::move(receiver));
}

void CookieHost::SetCookieFromString(
    const GURL& url,
    const net::SiteForCookies& /*site_for_cookies*/,
    const url::Origin& /*top_frame_origin*/,
    net::StorageAccessApiStatus /*storage_access_api_status*/,
    bool /*get_version_shared_memory*/,
    bool /*is_ad_tagged*/,
    bool /*apply_devtools_overrides*/,
    const std::string& cookie,
    SetCookieFromStringCallback callback) {
  net::CookieInclusionStatus status;
  std::unique_ptr<net::CanonicalCookie> canonical = net::CanonicalCookie::Create(
      url, cookie, base::Time::Now(), /*server_time=*/std::nullopt,
      /*cookie_partition_key=*/std::nullopt,
      net::CookieSourceType::kHTTP, &status);
  if (!canonical) {
    // Cookie was unparseable / rejected by Create(). Reply with null
    // response — that's the "GetCookiesOnSet failed" contract.
    std::move(callback).Run(/*response=*/nullptr);
    return;
  }

  cookie_store_->SetCanonicalCookieAsync(
      std::move(canonical), url, MakePermissiveOptions(),
      base::BindOnce(
          [](SetCookieFromStringCallback cb, net::CookieAccessResult /*r*/) {
            // v1 doesn't return the post-set cookies snapshot (the
            // GetCookiesOnSet optimization). Null response = client
            // falls back to a follow-up GetCookiesString.
            std::move(cb).Run(/*response=*/nullptr);
          },
          std::move(callback)),
      /*cookie_access_result=*/std::nullopt);
}

void CookieHost::GetCookiesString(
    const GURL& url,
    const net::SiteForCookies& /*site_for_cookies*/,
    const url::Origin& /*top_frame_origin*/,
    net::StorageAccessApiStatus /*storage_access_api_status*/,
    bool /*get_version_shared_memory*/,
    bool /*is_ad_tagged*/,
    bool /*apply_devtools_overrides*/,
    bool /*force_disable_third_party_cookies*/,
    GetCookiesStringCallback callback) {
  cookie_store_->GetCookieListWithOptionsAsync(
      url, MakePermissiveOptions(), net::CookiePartitionKeyCollection(),
      base::BindOnce(
          [](GetCookiesStringCallback cb,
             const net::CookieAccessResultList& included,
             const net::CookieAccessResultList& /*excluded*/) {
            std::string line = net::CanonicalCookie::BuildCookieLine(included);
            std::move(cb).Run(network::mojom::kInvalidCookieVersion,
                              /*version_buffer=*/base::ReadOnlySharedMemoryRegion(),
                              std::move(line));
          },
          std::move(callback)));
}

void CookieHost::CookiesEnabledFor(
    const GURL& /*url*/,
    const net::SiteForCookies& /*site_for_cookies*/,
    const url::Origin& /*top_frame_origin*/,
    net::StorageAccessApiStatus /*storage_access_api_status*/,
    bool /*apply_devtools_overrides*/,
    CookiesEnabledForCallback callback) {
  // v1 has no content-settings layer; cookies are always permitted.
  std::move(callback).Run(/*cookies_enabled=*/true);
}

void CookieHost::GetAllForUrl(
    const GURL& /*url*/,
    const net::SiteForCookies& /*site_for_cookies*/,
    const url::Origin& /*top_frame_origin*/,
    net::StorageAccessApiStatus /*storage_access_api_status*/,
    network::mojom::CookieManagerGetOptionsPtr /*options*/,
    bool /*is_ad_tagged*/,
    bool /*apply_devtools_overrides*/,
    bool /*force_disable_third_party_cookies*/,
    GetAllForUrlCallback callback) {
  // Cookie Store API (`document.cookieStore`). v1 returns an empty
  // list — sites degrade to document.cookie, which is fully wired.
  std::move(callback).Run({});
}

void CookieHost::SetCanonicalCookie(
    network::mojom::RestrictedCanonicalCookieParamsPtr /*params*/,
    const GURL& /*url*/,
    const net::SiteForCookies& /*site_for_cookies*/,
    const url::Origin& /*top_frame_origin*/,
    net::StorageAccessApiStatus /*storage_access_api_status*/,
    bool /*is_ad_tagged*/,
    bool /*apply_devtools_overrides*/,
    SetCanonicalCookieCallback callback) {
  // Cookie Store API write path — same v1 deferral as GetAllForUrl;
  // sites use document.cookie via SetCookieFromString.
  std::move(callback).Run(/*success=*/false);
}

void CookieHost::AddChangeListener(
    const GURL& /*url*/,
    const net::SiteForCookies& /*site_for_cookies*/,
    const url::Origin& /*top_frame_origin*/,
    net::StorageAccessApiStatus /*storage_access_api_status*/,
    mojo::PendingRemote<network::mojom::CookieChangeListener> /*listener*/,
    AddChangeListenerCallback callback) {
  // v1 doesn't notify on cookie changes — the listener pipe is
  // dropped immediately. Sites that depend on `cookiechange` events
  // (Cookie Store API) will not fire. Acknowledge so the caller's
  // Sync method doesn't deadlock.
  std::move(callback).Run();
}

}  // namespace liberation
