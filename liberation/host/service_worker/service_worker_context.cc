// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/service_worker/service_worker_context.h"

#include <utility>

#include "liberation/host/service_worker/embedded_worker_instance_client.h"
#include "liberation/host/service_worker/job_coordinator.h"

namespace liberation {

ServiceWorkerContext::ServiceWorkerContext()
    : client_container_host_(
          std::make_unique<ServiceWorkerContainerHostForClient>(this)),
      job_coordinator_(std::make_unique<JobCoordinator>(this)) {}

ServiceWorkerContext::~ServiceWorkerContext() = default;

void ServiceWorkerContext::BindContainerHostForClient(
    mojo::PendingReceiver<blink::mojom::ServiceWorkerContainerHost> receiver) {
  container_host_receivers_.Add(client_container_host_.get(),
                                std::move(receiver));
}

int64_t ServiceWorkerContext::AllocateRegistrationId() {
  return next_registration_id_++;
}

int64_t ServiceWorkerContext::AllocateVersionId() {
  return next_version_id_++;
}

void ServiceWorkerContext::BindEmbeddedWorkerInstanceClient(
    mojo::PendingReceiver<blink::mojom::EmbeddedWorkerInstanceClient>
        receiver) {
  EmbeddedWorkerInstanceClientImpl::BindReceiver(std::move(receiver));
}

void ServiceWorkerContext::BindScriptURLLoaderFactory(
    mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver) {
  if (url_loader_factory_binder_) {
    url_loader_factory_binder_.Run(std::move(receiver));
  }
  // If no binder is installed (e.g. a unit test that never calls
  // SetURLLoaderFactoryBinder), the receiver drops — the worker's script
  // fetch then fails fast, which is the correct degraded behavior.
}

void ServiceWorkerContext::RegisterDevToolsAgent(
    const std::string& worker_id,
    const GURL& script_url,
    mojo::PendingRemote<blink::mojom::DevToolsAgent> agent,
    mojo::PendingReceiver<blink::mojom::DevToolsAgentHost> agent_host) {
  if (devtools_agent_binder_) {
    devtools_agent_binder_.Run(worker_id, script_url, std::move(agent),
                               std::move(agent_host));
  }
  // No binder (DevTools disabled) → endpoints drop, worker runs un-inspected.
}

scoped_refptr<ServiceWorkerRegistration>
ServiceWorkerContext::RegisterForScope(
    const blink::mojom::ServiceWorkerRegistrationOptions& options,
    const blink::StorageKey& key) {
  // Upsert: re-register on an existing (key, scope) returns the
  // existing registration (upstream behavior — Register only creates
  // a new Version, not a new Registration).
  if (auto existing = FindRegistrationForScope(key, options.scope)) {
    return existing;
  }
  const int64_t id = AllocateRegistrationId();
  auto registration =
      base::MakeRefCounted<ServiceWorkerRegistration>(options, key, id);
  registrations_.emplace(id, registration);
  scope_index_.emplace(std::make_pair(key, options.scope), id);
  return registration;
}

scoped_refptr<ServiceWorkerRegistration>
ServiceWorkerContext::FindRegistrationForClientUrl(
    const blink::StorageKey& key,
    const GURL& client_url) {
  // Longest-prefix match over scopes under `key`. The scope index is
  // ordered by (StorageKey, GURL); GURL ordering sorts lexicographically
  // on the spec, which yields a useful but not "longest-match-first"
  // iteration. So scan the key's slice and remember the longest match.
  scoped_refptr<ServiceWorkerRegistration> best;
  size_t best_scope_len = 0;
  for (const auto& [scope_key, id] : scope_index_) {
    if (scope_key.first != key) {
      continue;
    }
    const GURL& scope = scope_key.second;
    // Service-worker scope matching is "client_url starts with scope"
    // as strings. Upstream's ServiceWorkerUtils::ScopeMatches does the
    // same after canonicalization, which both URLs have already gone
    // through by virtue of being GURLs.
    const std::string& scope_str = scope.spec();
    const std::string& client_str = client_url.spec();
    if (client_str.size() < scope_str.size()) {
      continue;
    }
    if (client_str.compare(0, scope_str.size(), scope_str) != 0) {
      continue;
    }
    if (scope_str.size() > best_scope_len) {
      best_scope_len = scope_str.size();
      auto it = registrations_.find(id);
      if (it != registrations_.end()) {
        best = it->second;
      }
    }
  }
  return best;
}

scoped_refptr<ServiceWorkerRegistration>
ServiceWorkerContext::FindRegistrationForScope(const blink::StorageKey& key,
                                               const GURL& scope) {
  auto it = scope_index_.find(std::make_pair(key, scope));
  if (it == scope_index_.end()) {
    return nullptr;
  }
  auto reg_it = registrations_.find(it->second);
  if (reg_it == registrations_.end()) {
    return nullptr;
  }
  return reg_it->second;
}

std::vector<scoped_refptr<ServiceWorkerRegistration>>
ServiceWorkerContext::GetRegistrationsForKey(const blink::StorageKey& key) {
  std::vector<scoped_refptr<ServiceWorkerRegistration>> result;
  for (const auto& [scope_key, id] : scope_index_) {
    if (scope_key.first != key) {
      continue;
    }
    auto reg_it = registrations_.find(id);
    if (reg_it != registrations_.end()) {
      result.push_back(reg_it->second);
    }
  }
  return result;
}

}  // namespace liberation
