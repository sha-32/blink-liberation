// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/interface_broker.h"

#include <utility>

#include "base/notreached.h"
#include "base/task/single_thread_task_runner.h"

namespace liberation {

InterfaceBroker::InterfaceBroker() = default;
InterfaceBroker::~InterfaceBroker() = default;

blink::CrossVariantMojoReceiver<
    blink::mojom::BrowserInterfaceBrokerInterfaceBase>
InterfaceBroker::Reset(scoped_refptr<base::SingleThreadTaskRunner>) {
  // Reset() supports embedders that swap in a new browser-side broker
  // (cross-origin navigation in upstream Chromium, worker re-binding).
  // Our host is the only broker, single-process, never swapped. If this
  // fires, a Blink subsystem is doing something we haven't accounted
  // for yet — investigate before papering over.
  NOTREACHED();
}

void InterfaceBroker::GetInterface(
    mojo::GenericPendingReceiver receiver) const {
  if (!receiver.interface_name()) {
    return;
  }
  const std::string name(*receiver.interface_name());

  // Testing overrides take priority over production binders, matching
  // upstream Blink's TestableBrowserInterfaceBrokerProxy semantics.
  auto test_it = testing_overrides_.find(name);
  if (test_it != testing_overrides_.end()) {
    test_it->second.Run(receiver.PassPipe());
    return;
  }

  auto it = mojo_binders_.find(name);
  if (it != mojo_binders_.end()) {
    it->second.Run(receiver.PassPipe());
    return;
  }

  // Unknown interface: leave the receiver unbound. Blink degrades — the
  // remote end gets a disconnect signal and the feature gracefully
  // errors. This is the contract for "feature not available in this
  // host," which covers everything we deliberately don't implement
  // (WebUSB, geolocation, push notifications, etc.).
}

bool InterfaceBroker::SetBinderForTesting(
    const std::string& name,
    base::RepeatingCallback<void(mojo::ScopedMessagePipeHandle)> binder) const {
  if (!binder) {
    testing_overrides_.erase(name);
    return true;
  }
  auto [it, inserted] =
      testing_overrides_.try_emplace(name, std::move(binder));
  return inserted;
}

void InterfaceBroker::RegisterMojoBinder(std::string name, MojoBinder binder) {
  mojo_binders_[std::move(name)] = std::move(binder);
}

}  // namespace liberation
