// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_SERVICE_WORKER_REGISTER_JOB_H_
#define LIBERATION_HOST_SERVICE_WORKER_REGISTER_JOB_H_

#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "liberation/host/service_worker/service_worker_registration.h"
#include "liberation/host/service_worker/service_worker_version.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_error_type.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration_options.mojom.h"
#include "url/gurl.h"

namespace liberation {

class ServiceWorkerContext;

// Orchestrates a single navigator.serviceWorker.register() call:
// find-or-create Registration → create Version → drive INSTALLING /
// INSTALLED / ACTIVATING / ACTIVATED state transitions → invoke
// callbacks with the final Registration.
//
// Phase 4.10c flow (no real worker):
//   Start()
//     → context.RegisterForScope() creates/upserts Registration
//     → allocate Version (Status::NEW)
//     → registration.SetInstallingVersion(version)
//     → version.StartWorker(OnWorkerStarted)
//   OnWorkerStarted()
//     → version.SetStatus(INSTALLING)
//     → version.RunInstallEvent(OnInstallCompleted)
//   OnInstallCompleted()
//     → version.SetStatus(INSTALLED)
//     → registration.SetWaitingVersion(version)  (clears installing slot)
//     → version.SetStatus(ACTIVATING)
//     → version.RunActivateEvent(OnActivateCompleted)
//   OnActivateCompleted()
//     → version.SetStatus(ACTIVATED)
//     → registration.SetActiveVersion(version)  (clears waiting slot)
//     → fire registration callbacks (kNone + registration)
//     → tell JobCoordinator to FinishJob and dequeue the next
//
// All transitions go through PostTask via Version::StartWorker /
// RunInstallEvent / RunActivateEvent — even though the inner logic
// is synthetic, the upstream's async control-flow shape is preserved
// so 4.10d can drop in real EmbeddedWorker startup without
// re-shaping the job.
//
// Held by RAII inside JobCoordinator's per-scope queue; FinishJob
// pops it from the queue once Done() runs.
class RegisterJob {
 public:
  using RegistrationCallback =
      base::OnceCallback<void(blink::mojom::ServiceWorkerErrorType error,
                              const std::string& error_msg,
                              scoped_refptr<ServiceWorkerRegistration>
                                  registration)>;

  RegisterJob(ServiceWorkerContext* context,
              const GURL& script_url,
              blink::mojom::ServiceWorkerRegistrationOptions options,
              const blink::StorageKey& key);

  RegisterJob(const RegisterJob&) = delete;
  RegisterJob& operator=(const RegisterJob&) = delete;

  ~RegisterJob();

  // Coalescing: multiple register() calls before this job runs queue
  // up callbacks; all fire with the same result.
  void AddCallback(RegistrationCallback callback);

  // Begin the orchestration. `done` runs after the registration
  // callbacks have fired (after Complete()); JobCoordinator uses it
  // to dequeue this job and advance to the next.
  void Start(base::OnceClosure done);

  const GURL& scope() const { return options_.scope; }
  const blink::StorageKey& key() const { return key_; }

 private:
  void OnWorkerStarted(bool success);
  void OnInstallCompleted(bool success);
  void OnActivateCompleted(bool success);
  void Complete(blink::mojom::ServiceWorkerErrorType error,
                const std::string& error_msg);

  const raw_ptr<ServiceWorkerContext> context_;
  const GURL script_url_;
  const blink::mojom::ServiceWorkerRegistrationOptions options_;
  const blink::StorageKey key_;

  scoped_refptr<ServiceWorkerRegistration> registration_;
  scoped_refptr<ServiceWorkerVersion> new_version_;

  std::vector<RegistrationCallback> callbacks_;
  base::OnceClosure done_;

  base::WeakPtrFactory<RegisterJob> weak_factory_{this};
};

}  // namespace liberation

#endif  // LIBERATION_HOST_SERVICE_WORKER_REGISTER_JOB_H_
