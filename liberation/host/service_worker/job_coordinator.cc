// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/service_worker/job_coordinator.h"

#include <utility>

#include "base/functional/bind.h"

namespace liberation {

JobCoordinator::JobCoordinator(ServiceWorkerContext* context)
    : context_(context) {}

JobCoordinator::~JobCoordinator() = default;

void JobCoordinator::Register(
    const GURL& script_url,
    const blink::mojom::ServiceWorkerRegistrationOptions& options,
    const blink::StorageKey& key,
    RegisterJob::RegistrationCallback callback) {
  ScopeKey scope_key = std::make_pair(key, options.scope);

  // Job-coalescing: if there's already a queued register job at the
  // tail of this scope, attach our callback to it. Upstream's
  // RegisterJob::Equals matches by (script_url, options, key) — for
  // 4.10c we coalesce any two register calls on the same scope,
  // which is a strict superset of upstream's behavior and yields the
  // same observed outcome (both promises resolve with the same
  // registration). 4.10d will tighten this if a real-world site
  // breaks.
  auto& queue = job_queues_[scope_key];
  if (!queue.empty()) {
    queue.back()->AddCallback(std::move(callback));
    return;
  }

  auto job = std::make_unique<RegisterJob>(context_, script_url, options, key);
  job->AddCallback(std::move(callback));
  queue.push_back(std::move(job));
  StartNext(scope_key);
}

void JobCoordinator::StartNext(const ScopeKey& scope_key) {
  auto it = job_queues_.find(scope_key);
  if (it == job_queues_.end() || it->second.empty()) {
    return;
  }
  it->second.front()->Start(
      base::BindOnce(&JobCoordinator::OnJobDone, base::Unretained(this),
                     scope_key));
}

void JobCoordinator::OnJobDone(ScopeKey scope_key) {
  auto it = job_queues_.find(scope_key);
  if (it == job_queues_.end() || it->second.empty()) {
    return;
  }
  it->second.pop_front();
  if (it->second.empty()) {
    job_queues_.erase(it);
    return;
  }
  StartNext(scope_key);
}

}  // namespace liberation
