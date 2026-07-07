// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_RUNTIME_INIT_H_
#define LIBERATION_HOST_RUNTIME_INIT_H_

namespace liberation {

class InterfaceBroker;
class ServiceWorkerContext;
class IndexedDBContext;
class DevToolsServer;

// Brings the Blink engine up in-process: initializes base/, ICU, Mojo
// Core, the main-thread task executor, the GPU context, the URL
// loader factory, and the liberation::host Platform; registers
// in-process binders with the broker; hands the Platform to Blink.
//
// Idempotent: calling more than once is a no-op after the first call.
// Must be invoked on the thread that will host the engine; that thread
// becomes Blink's main thread for the lifetime of the process.
void RuntimeInit();

// Test-only accessor for the long-lived InterfaceBroker created by
// RuntimeInit(). Returns nullptr before RuntimeInit() runs. Smoke
// tests use this to drive Mojo dispatches that the real engine would
// drive via Blink subsystems.
InterfaceBroker* GetInterfaceBrokerForTesting();

// Test-only accessor for the process-lifetime ServiceWorkerContext created
// by RuntimeInit(). Returns nullptr before RuntimeInit() runs. Lets smoke
// tests inspect worker lifecycle state (running/stopped, idle restart) that
// isn't observable through the renderer-facing Mojo surface.
ServiceWorkerContext* GetServiceWorkerContextForTesting();

// Test-only accessor for the process-lifetime IndexedDBContext created by
// RuntimeInit(). Returns nullptr before RuntimeInit() runs. Smoke tests
// drive the IndexedDB Mojo surface (IDBFactory) via the broker; this
// accessor exists for symmetry and future state inspection.
IndexedDBContext* GetIndexedDBContextForTesting();

// Test-only accessor for the process-lifetime DevToolsServer created by
// RuntimeInit() when --remote-debugging-port is present. Returns nullptr
// before RuntimeInit() runs or when the flag was absent / the listen socket
// failed. Smoke tests read port() to connect a client to the CDP endpoint.
DevToolsServer* GetDevToolsServerForTesting();

}  // namespace liberation

#endif  // LIBERATION_HOST_RUNTIME_INIT_H_
