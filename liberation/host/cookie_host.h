// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_COOKIE_HOST_H_
#define LIBERATION_HOST_COOKIE_HOST_H_

#include <string>

#include "base/memory/raw_ptr.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "services/network/public/mojom/restricted_cookie_manager.mojom.h"

namespace net {
class CookieStore;
}  // namespace net

namespace liberation {

// liberation/host's cookie subsystem — the browser-side of
// document.cookie and the CookieStore API. Backed by a single
// in-memory net::CookieMonster shared with URLLoaderFactory's
// URLRequestContext so fetch's Set-Cookie path and script-side reads
// stay coherent.
//
// v1 deviates from upstream's RestrictedCookieManager in two ways:
// - Single binding for the whole host. Upstream binds per-origin so
//   compromised renderers can't read other origins' cookies. We have
//   one trusted in-process Blink; cross-origin checks live in Blink's
//   CookieJar layer.
// - get_version_shared_memory optimization is not implemented;
//   GetCookiesString always returns kInvalidCookieVersion + null
//   region, which falls back to the full-IPC read path.
//
// Dual-interface pattern (PLAN.md "Versions"):
// - Mojo path: CookieHost. Used by Blink today. Deleted in
//   liberation-N.
// - Direct path: CookieHostDirect. liberation-N keeps; populates as
//   the real direct-call API stabilizes. Empty for now.

// ------ Direct path (kept by vN) ----------------------------------------

class CookieHostDirect {
 public:
  CookieHostDirect(const CookieHostDirect&) = delete;
  CookieHostDirect& operator=(const CookieHostDirect&) = delete;
  virtual ~CookieHostDirect() = default;

 protected:
  CookieHostDirect() = default;
};

// ------ Mojo path (deleted by vN) ---------------------------------------

class CookieHost : public network::mojom::RestrictedCookieManager {
 public:
  // `cookie_store` must outlive this host. In runtime_init, the
  // URLLoaderFactory's URLRequestContext owns it.
  explicit CookieHost(net::CookieStore* cookie_store);
  CookieHost(const CookieHost&) = delete;
  CookieHost& operator=(const CookieHost&) = delete;
  ~CookieHost() override;

  void BindReceiver(
      mojo::PendingReceiver<network::mojom::RestrictedCookieManager> receiver);

  // network::mojom::RestrictedCookieManager.
  void GetAllForUrl(const GURL& url,
                    const net::SiteForCookies& site_for_cookies,
                    const url::Origin& top_frame_origin,
                    net::StorageAccessApiStatus storage_access_api_status,
                    network::mojom::CookieManagerGetOptionsPtr options,
                    bool is_ad_tagged,
                    bool apply_devtools_overrides,
                    bool force_disable_third_party_cookies,
                    GetAllForUrlCallback callback) override;
  void SetCanonicalCookie(
      network::mojom::RestrictedCanonicalCookieParamsPtr params,
      const GURL& url,
      const net::SiteForCookies& site_for_cookies,
      const url::Origin& top_frame_origin,
      net::StorageAccessApiStatus storage_access_api_status,
      bool is_ad_tagged,
      bool apply_devtools_overrides,
      SetCanonicalCookieCallback callback) override;
  void AddChangeListener(
      const GURL& url,
      const net::SiteForCookies& site_for_cookies,
      const url::Origin& top_frame_origin,
      net::StorageAccessApiStatus storage_access_api_status,
      mojo::PendingRemote<network::mojom::CookieChangeListener> listener,
      AddChangeListenerCallback callback) override;
  void SetCookieFromString(
      const GURL& url,
      const net::SiteForCookies& site_for_cookies,
      const url::Origin& top_frame_origin,
      net::StorageAccessApiStatus storage_access_api_status,
      bool get_version_shared_memory,
      bool is_ad_tagged,
      bool apply_devtools_overrides,
      const std::string& cookie,
      SetCookieFromStringCallback callback) override;
  void GetCookiesString(const GURL& url,
                        const net::SiteForCookies& site_for_cookies,
                        const url::Origin& top_frame_origin,
                        net::StorageAccessApiStatus storage_access_api_status,
                        bool get_version_shared_memory,
                        bool is_ad_tagged,
                        bool apply_devtools_overrides,
                        bool force_disable_third_party_cookies,
                        GetCookiesStringCallback callback) override;
  void CookiesEnabledFor(const GURL& url,
                         const net::SiteForCookies& site_for_cookies,
                         const url::Origin& top_frame_origin,
                         net::StorageAccessApiStatus storage_access_api_status,
                         bool apply_devtools_overrides,
                         CookiesEnabledForCallback callback) override;

 private:
  // Not owned. URLRequestContext (held by URLLoaderFactory) keeps the
  // CookieMonster alive for the host's lifetime.
  raw_ptr<net::CookieStore> cookie_store_;
  mojo::ReceiverSet<network::mojom::RestrictedCookieManager> receivers_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_COOKIE_HOST_H_
