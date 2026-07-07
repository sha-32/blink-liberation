// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/service_worker/register_job.h"

#include <utility>

#include "base/functional/bind.h"
#include "liberation/host/service_worker/service_worker_context.h"

namespace liberation {

RegisterJob::RegisterJob(
    ServiceWorkerContext* context,
    const GURL& script_url,
    blink::mojom::ServiceWorkerRegistrationOptions options,
    const blink::StorageKey& key)
    : context_(context),
      script_url_(script_url),
      options_(std::move(options)),
      key_(key) {}

RegisterJob::~RegisterJob() = default;

void RegisterJob::AddCallback(RegistrationCallback callback) {
  callbacks_.push_back(std::move(callback));
}

void RegisterJob::Start(base::OnceClosure done) {
  done_ = std::move(done);

  registration_ = context_->RegisterForScope(options_, key_);

  // Allocate the new Version. id is monotonic; the version takes a
  // strong ref via Registration's installing slot below.
  const int64_t version_id = context_->AllocateVersionId();
  new_version_ = base::MakeRefCounted<ServiceWorkerVersion>(
      version_id, registration_->id(), script_url_, options_.scope, key_,
      context_);

  // Install slot. Listeners (RegistrationObjectHosts) see the change
  // via OnVersionAttributesChanged.
  registration_->SetInstallingVersion(new_version_);

  new_version_->StartWorker(base::BindOnce(
      &RegisterJob::OnWorkerStarted, weak_factory_.GetWeakPtr()));
}

void RegisterJob::OnWorkerStarted(bool success) {
  if (!success) {
    Complete(blink::mojom::ServiceWorkerErrorType::kAbort,
             "StartWorker failed.");
    return;
  }
  new_version_->SetStatus(ServiceWorkerVersion::Status::INSTALLING);
  new_version_->RunInstallEvent(base::BindOnce(
      &RegisterJob::OnInstallCompleted, weak_factory_.GetWeakPtr()));
}

void RegisterJob::OnInstallCompleted(bool success) {
  if (!success) {
    new_version_->SetStatus(ServiceWorkerVersion::Status::REDUNDANT);
    registration_->SetInstallingVersion(nullptr);
    Complete(blink::mojom::ServiceWorkerErrorType::kInstall,
             "Install event failed.");
    return;
  }
  new_version_->SetStatus(ServiceWorkerVersion::Status::INSTALLED);

  // Promote installing → waiting. The slot mutations fire
  // OnVersionAttributesChanged on registration listeners; the
  // sequence "clear installing, set waiting" matches upstream's
  // ServiceWorkerRegistration::SetWaitingVersion behavior.
  registration_->SetInstallingVersion(nullptr);
  registration_->SetWaitingVersion(new_version_);

  // In a multi-controllee world activation can wait for old
  // controllees to unload. v1 has no controllees yet — activate
  // immediately.
  new_version_->SetStatus(ServiceWorkerVersion::Status::ACTIVATING);
  new_version_->RunActivateEvent(base::BindOnce(
      &RegisterJob::OnActivateCompleted, weak_factory_.GetWeakPtr()));
}

void RegisterJob::OnActivateCompleted(bool success) {
  if (!success) {
    new_version_->SetStatus(ServiceWorkerVersion::Status::REDUNDANT);
    registration_->SetWaitingVersion(nullptr);
    Complete(blink::mojom::ServiceWorkerErrorType::kActivate,
             "Activate event failed.");
    return;
  }
  new_version_->SetStatus(ServiceWorkerVersion::Status::ACTIVATED);

  // Promote waiting → active.
  registration_->SetWaitingVersion(nullptr);
  registration_->SetActiveVersion(new_version_);

  Complete(blink::mojom::ServiceWorkerErrorType::kNone, std::string());
}

void RegisterJob::Complete(blink::mojom::ServiceWorkerErrorType error,
                           const std::string& error_msg) {
  auto callbacks = std::move(callbacks_);
  for (auto& callback : callbacks) {
    std::move(callback).Run(error, error_msg, registration_);
  }
  // Hand control back to the JobCoordinator; this may delete `this`.
  if (done_) {
    std::move(done_).Run();
  }
}

}  // namespace liberation
