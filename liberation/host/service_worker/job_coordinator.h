// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SERVICE_WORKER_JOB_COORDINATOR_H_
#define LIBERATION_HOST_SERVICE_WORKER_JOB_COORDINATOR_H_

#include <map>
#include <memory>
#include <utility>

#include "base/containers/circular_deque.h"
#include "base/memory/raw_ptr.h"
#include "liberation/host/service_worker/register_job.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration_options.mojom.h"
#include "url/gurl.h"

namespace liberation {

class ServiceWorkerContext;

// Serializes register/(future)unregister/update jobs per
// (StorageKey, scope). A second register() on the same scope queues
// behind the first — matching upstream's JobCoordinator semantics so
// concurrent register/update calls observe consistent state.
//
// Phase 4.10c covers register only; unregister + update arrive in
// 4.10c+/4.10d as needed.
class JobCoordinator {
 public:
  explicit JobCoordinator(ServiceWorkerContext* context);

  JobCoordinator(const JobCoordinator&) = delete;
  JobCoordinator& operator=(const JobCoordinator&) = delete;

  ~JobCoordinator();

  // Enqueue a register() call. If the per-scope queue was empty, the
  // job starts immediately; otherwise it waits behind earlier jobs
  // and runs after they call FinishJob.
  void Register(const GURL& script_url,
                const blink::mojom::ServiceWorkerRegistrationOptions& options,
                const blink::StorageKey& key,
                RegisterJob::RegistrationCallback callback);

 private:
  using ScopeKey = std::pair<blink::StorageKey, GURL>;

  void StartNext(const ScopeKey& scope_key);
  void OnJobDone(ScopeKey scope_key);

  const raw_ptr<ServiceWorkerContext> context_;

  // Per-scope FIFO queue. The job at the front is in-flight; the rest
  // wait. When the front finishes, it's popped and StartNext fires
  // the next one.
  std::map<ScopeKey, base::circular_deque<std::unique_ptr<RegisterJob>>>
      job_queues_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SERVICE_WORKER_JOB_COORDINATOR_H_
