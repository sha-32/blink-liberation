// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_INTERFACE_BROKER_H_
#define LIBERATION_HOST_INTERFACE_BROKER_H_

#include <map>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "mojo/public/cpp/system/message_pipe.h"
#include "third_party/blink/public/mojom/browser_interface_broker.mojom-shared.h"
#include "third_party/blink/public/platform/browser_interface_broker_proxy.h"
#include "third_party/blink/public/platform/cross_variant_mojo_util.h"

namespace base {
class SingleThreadTaskRunner;
}

namespace liberation {

// The seam between Blink and the Project Liberation host. Blink calls
// GetInterface() whenever it needs a service from the browser side
// (storage, service workers, URL loader, devtools, ...). Subsystem hosts
// register themselves with the broker as they bring themselves up; the
// broker dispatches incoming receivers to the right implementation.
//
// Two registration paths exist by design — see PLAN.md "Versions":
//
//   1. Mojo-bound shim (RegisterMojoBinder). The path Blink uses today.
//      Receivers come in with a typed name; the binder pulls them into
//      the in-process implementation. This shim is what `liberation-N`
//      deletes as it rewrites Blink call sites to skip Mojo.
//
//   2. Parallel raw-virtual (RegisterDirect<T> / GetDirect<T>). Same
//      intent, different lookup. Host code (and eventually patched
//      Blink) asks for "the StorageHost" or "the ServiceWorkerHost" by
//      type, no Mojo round-trip. `liberation-N` keeps this; the Mojo
//      binder above is what goes away.
//
// Both paths reference the same underlying implementations; the broker
// is just a dispatch table.
//
// Lifetime: owned by the host (Phase 4.6+). All registered binders /
// direct impls must outlive the broker.
class InterfaceBroker : public blink::BrowserInterfaceBrokerProxy {
 public:
  using MojoBinder =
      base::RepeatingCallback<void(mojo::ScopedMessagePipeHandle)>;

  InterfaceBroker();
  InterfaceBroker(const InterfaceBroker&) = delete;
  InterfaceBroker& operator=(const InterfaceBroker&) = delete;
  ~InterfaceBroker() override;

  // blink::BrowserInterfaceBrokerProxy.
  blink::CrossVariantMojoReceiver<
      blink::mojom::BrowserInterfaceBrokerInterfaceBase>
  Reset(scoped_refptr<base::SingleThreadTaskRunner> task_runner) override;
  void GetInterface(mojo::GenericPendingReceiver receiver) const override;
  bool SetBinderForTesting(
      const std::string& name,
      base::RepeatingCallback<void(mojo::ScopedMessagePipeHandle)> binder)
      const override;

  // Mojo-side registration. Sub-system hosts (Phase 4.7+) call this
  // during bring-up to claim interface names they implement. Deleted in
  // liberation-N as call sites migrate to the direct path.
  void RegisterMojoBinder(std::string name, MojoBinder binder);

  // Direct-side registration. T is the raw-virtual interface a subsystem
  // host exposes (e.g. liberation::StorageHost). vN keeps this when the
  // Mojo path goes away.
  template <typename T>
  void RegisterDirect(T* impl) {
    direct_impls_[TypeId<T>()] = impl;
  }

  template <typename T>
  T* GetDirect() const {
    auto it = direct_impls_.find(TypeId<T>());
    return it == direct_impls_.end() ? nullptr : static_cast<T*>(it->second);
  }

 private:
  // Chromium is built with -fno-rtti, so std::type_index / typeid() are
  // unavailable. We synthesize a unique ID per type from the address of
  // a per-instantiation static — no RTTI, no runtime cost.
  template <typename T>
  static const void* TypeId() {
    static const char id = 0;
    return &id;
  }

  // Mojo path: interface-name -> binder. Populated at host bring-up,
  // then immutable.
  std::map<std::string, MojoBinder> mojo_binders_;

  // Testing override path. Blink's test infra calls SetBinderForTesting
  // on a const broker reference; mutable lets us record those.
  mutable std::map<std::string, MojoBinder> testing_overrides_;

  // Direct path: type-id pointer -> raw pointer to impl. Host owns the
  // impls.
  std::map<const void*, void*> direct_impls_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_INTERFACE_BROKER_H_
