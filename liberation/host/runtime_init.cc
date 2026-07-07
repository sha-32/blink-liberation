// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/runtime_init.h"

#include <atomic>
#include <memory>
#include <string>
#include <utility>

#include "base/at_exit.h"
#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/i18n/icu_util.h"
#include "base/path_service.h"
#include "base/memory/scoped_refptr.h"
#include "base/no_destructor.h"
#include "base/memory/discardable_memory_allocator.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "components/discardable_memory/service/discardable_shared_memory_manager.h"
#include "gin/v8_initializer.h"
#include "liberation/host/cookie_host.h"
#include "liberation/host/devtools/devtools_server.h"
#include "liberation/host/event_loop.h"
#include "liberation/host/gpu_context.h"
#include "liberation/host/indexed_db/indexed_db_context.h"
#include "liberation/host/interface_broker.h"
#include "liberation/host/platform.h"
#include "liberation/host/service_worker/service_worker_context.h"
#include "liberation/host/storage_host.h"
#include "liberation/host/surface.h"
#include "liberation/host/url_loader.h"
#include "mojo/core/embedder/embedder.h"
#include "mojo/public/cpp/bindings/binder_map.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/system/message_pipe.h"
#include "services/network/public/mojom/restricted_cookie_manager.mojom.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "third_party/blink/public/mojom/devtools/devtools_agent.mojom.h"
#include "third_party/blink/public/mojom/dom_storage/dom_storage.mojom.h"
#include "third_party/blink/public/mojom/indexeddb/indexeddb.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_container.mojom.h"
#include "third_party/blink/public/platform/platform.h"
#include "third_party/blink/public/platform/web_connection_type.h"
#include "third_party/blink/public/platform/web_network_state_notifier.h"
#include "third_party/skia/include/codec/SkCodec.h"
#include "third_party/skia/include/codec/SkPngRustDecoder.h"
#include "ui/base/resource/resource_bundle.h"
#include "url/gurl.h"
#include "third_party/blink/public/web/blink.h"

namespace liberation {

namespace {

std::atomic<bool> g_initialized{false};

// Long-lived host modules. Constructed on first RuntimeInit() call,
// never destroyed (process-lifetime). The Platform pointer escapes to
// Blink via CreateMainThreadAndInitialize() and must outlive the
// engine's main thread, so leaking is the correct semantics here.
base::AtExitManager* g_at_exit = nullptr;
EventLoop* g_event_loop = nullptr;
InterfaceBroker* g_broker = nullptr;
Platform* g_platform = nullptr;
URLLoaderFactory* g_url_loader_factory = nullptr;
DomStorageHost* g_dom_storage_host = nullptr;
CookieHost* g_cookie_host = nullptr;
ServiceWorkerContext* g_service_worker_context = nullptr;
IndexedDBContext* g_indexed_db_context = nullptr;
DevToolsServer* g_devtools_server = nullptr;
Surface* g_surface = nullptr;
scoped_refptr<GpuContext>* g_gpu_context = nullptr;

}  // namespace

void RuntimeInit() {
  if (g_initialized.exchange(true)) {
    return;
  }

  // AtExit must outlive every base/-managed singleton.
  g_at_exit = new base::AtExitManager();

  // CommandLine — Blink and base both read flags at init. Embedders
  // that want real flags should call base::CommandLine::Init() before
  // RuntimeInit(); otherwise we install an empty one so reads return
  // defaults.
  if (!base::CommandLine::InitializedForCurrentProcess()) {
    base::CommandLine::Init(0, nullptr);
  }

  // ICU — required by WTF for collation, locale-aware string ops,
  // BiDi, ...
  CHECK(base::i18n::InitializeICU());

  // Register Skia's PNG decoder. Skia's Fontations font backend asserts a "png"
  // decoder is registered (SkTypeface_fontations) — it decodes PNG-based color
  // glyph tables (sbix/CBDT) — and CHECK-fails otherwise. Real Chromium
  // registers codecs during renderer startup; the host must do it explicitly.
  // Match blink (blink_fuzzer_test_support) and use the Rust PNG decoder.
  SkCodecs::Register(SkPngRustDecoder::Decoder());

  // Blink data resources — UA stylesheets (html.css, svg.css,
  // mediaControls.css, ...), inspector assets, etc. — ship compiled into pak
  // files and are reached through Platform::GetDataResource*
  // (data_resource_helper.cc). The host's GN `repack("resources")` target
  // combines them into liberation_resources.pak, staged next to the binary
  // (data_deps). Without it the host has NO UA stylesheet: every page
  // mis-lays-out, and any page that parses an <svg>/<video> aborts in
  // CSSDefaultStyleSheets::VerifyUniversalRuleCount (the lazily-loaded svg /
  // media-controls sheets come back empty). Load it into the shared
  // ResourceBundle; Platform::GetDataResourceString serves IDs from it.
  // Non-fatal if absent — GetDataResourceString then returns empty (the
  // pre-4.13d behavior).
  if (!ui::ResourceBundle::HasSharedInstance()) {
    base::FilePath exe_dir;
    if (base::PathService::Get(base::DIR_EXE, &exe_dir)) {
      const base::FilePath pak =
          exe_dir.Append(FILE_PATH_LITERAL("liberation_resources.pak"));
      if (base::PathExists(pak)) {
        ui::ResourceBundle::InitSharedInstanceWithPakPath(pak);
      }
    }
  }

  // Thread pool — //net's URLRequestContextBuilder posts background tasks
  // (loopback probes, DNS, etc.) during Build(), and Blink's main-thread
  // scheduler may post to it; without an initialized thread pool those
  // CHECK-fail. Created before the EventLoop so the scheduler can use it.
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("liberation");

  // Initialize Blink's allocators/WTF/Oilpan main-thread state. This MUST run
  // before the WebThreadScheduler is created (the scheduler allocates task
  // queues through blink::Partitions::FastMalloc, which CHECK-fails otherwise)
  // — the public Platform::InitializeBlink contract. The bundled
  // CreateMainThreadAndInitialize path did this internally; the real-scheduler
  // (InitializeMainThread) path requires the embedder to call it explicitly.
  blink::Platform::InitializeBlink();

  // Event loop owns Blink's real main-thread WebThreadScheduler (installs the
  // thread's sequence manager + IO pump); must exist before Blink or Mojo Core
  // start posting tasks during their own init. Handed to blink::Initialize()
  // below.
  g_event_loop = new EventLoop();

  // Mojo Core — bindings infrastructure. We never create real IPC
  // channels (single-process), but the bindings runtime still needs
  // the embedder initialized to dispatch in-process messages.
  mojo::core::Init();

  // Interface broker — single dispatch table for the in-process
  // browser-side surface Blink expects.
  g_broker = new InterfaceBroker();

  // GPU context — refcounted; escapes to Blink later.
  g_gpu_context = new scoped_refptr<GpuContext>(new GpuContext());

  // Surface — host-side presentation pipeline. The embedder's
  // BlinkSurface is attached later via the C-API (PLAN.md), so 4.8a
  // just stands the object up and registers it on the direct path.
  // Compositor wiring lands in 4.8b/c.
  g_surface = new Surface();
  g_broker->RegisterDirect<Surface>(g_surface);

  // URL loader factory — owns its URLRequestContext. Register a
  // Mojo binder on the broker so Blink's fetch path can reach it
  // via GetInterface("network.mojom.URLLoaderFactory").
  g_url_loader_factory = new URLLoaderFactory();
  g_broker->RegisterMojoBinder(
      network::mojom::URLLoaderFactory::Name_,
      base::BindRepeating([](mojo::ScopedMessagePipeHandle pipe) {
        g_url_loader_factory->BindReceiver(
            mojo::PendingReceiver<network::mojom::URLLoaderFactory>(
                std::move(pipe)));
      }));

  // DOM storage host — entry point for localStorage/sessionStorage.
  // Blink's StorageController acquires this via the broker; the
  // returned DomStorage pipe hands out per-origin StorageArea bindings.
  // v1: in-memory only (4.9b/4.9c fill in the backing).
  g_dom_storage_host = new DomStorageHost();
  g_broker->RegisterMojoBinder(
      blink::mojom::DomStorageProvider::Name_,
      base::BindRepeating([](mojo::ScopedMessagePipeHandle pipe) {
        g_dom_storage_host->BindProvider(
            mojo::PendingReceiver<blink::mojom::DomStorageProvider>(
                std::move(pipe)));
      }));

  // Cookie host — backs document.cookie. Shares the URLLoaderFactory's
  // CookieMonster so Set-Cookie headers from fetch and document.cookie
  // writes see one coherent store.
  g_cookie_host = new CookieHost(g_url_loader_factory->cookie_store());
  g_broker->RegisterMojoBinder(
      network::mojom::RestrictedCookieManager::Name_,
      base::BindRepeating([](mojo::ScopedMessagePipeHandle pipe) {
        g_cookie_host->BindReceiver(
            mojo::PendingReceiver<network::mojom::RestrictedCookieManager>(
                std::move(pipe)));
      }));

  // Service-worker context — entry point for navigator.serviceWorker.
  // v1 4.10a registers the For-Client ContainerHost only; every method
  // returns kAbort. 4.10b..f progressively replace the kAbort impls
  // with the real registration / version / fetch-interception paths.
  // The For-ServiceWorker variant exists in the header but stays
  // unconstructed until 4.10d brings up worker execution contexts.
  //
  // Note: blink.mojom.ServiceWorkerContainerHost is normally an
  // associated interface bundled into NavigationClient; until the
  // renderer-side adapter lands (the LocalFrameClient gap documented
  // in 4.10-service-worker.md), the binder accepts no real calls.
  // Registering it now keeps the broker dispatch table in sync with
  // the design doc and lets the 4.10f smoke test drive Mojo directly.
  g_service_worker_context = new ServiceWorkerContext();
  g_broker->RegisterMojoBinder(
      blink::mojom::ServiceWorkerContainerHost::Name_,
      base::BindRepeating([](mojo::ScopedMessagePipeHandle pipe) {
        g_service_worker_context->BindContainerHostForClient(
            mojo::PendingReceiver<blink::mojom::ServiceWorkerContainerHost>(
                std::move(pipe)));
      }));
  // Let a starting worker reach the URLLoaderFactory for its top-level
  // script fetch (4.10d.2). The service_worker subsystem is a peer GN
  // target that can't depend back on liberation/host, so the factory is
  // injected as a binder callback rather than referenced directly.
  // The worker's own script/subresource loads must bypass SW interception
  // (a worker can't intercept the very fetch that's starting it), so bind a
  // non-consulting receiver here.
  g_service_worker_context->SetURLLoaderFactoryBinder(base::BindRepeating(
      [](mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver) {
        g_url_loader_factory->BindReceiverWithoutServiceWorker(
            std::move(receiver));
      }));
  // Let document/page fetches (the consulting path) reach the SW registration
  // map for fetch interception (Phase 4.10e).
  g_url_loader_factory->SetServiceWorkerContext(g_service_worker_context);

  // IndexedDB context — entry point for window.indexedDB. v1 4.11a
  // registers the IDBFactory binder; the skeleton reports a clean error on
  // Open until 4.11c brings up the real open/versionchange path. Like
  // blink.mojom.ServiceWorkerContainerHost, IDBFactory is normally reached
  // from a real document/worker via the renderer-side adapter (the
  // LocalFrameClient gap, see 4.10-service-worker.md); registering it now
  // keeps the broker table in sync and lets the 4.11 smoke tests drive
  // Mojo directly. v1 storage is in-memory (process lifetime).
  g_indexed_db_context = new IndexedDBContext();
  g_broker->RegisterMojoBinder(
      blink::mojom::IDBFactory::Name_,
      base::BindRepeating([](mojo::ScopedMessagePipeHandle pipe) {
        g_indexed_db_context->BindFactory(
            mojo::PendingReceiver<blink::mojom::IDBFactory>(std::move(pipe)));
      }));

  // DevTools server — the CDP/WebSocket endpoint (Phase 4.12). Gated on
  // --remote-debugging-port so the default host bring-up and the existing
  // smoke tests (which pass no flag) are unaffected: no flag, no listening
  // socket. A port of 0 picks an ephemeral port. The chosen port + browser
  // GUID are written to a "DevToolsActivePort" file in the working directory
  // so an external driver can discover the endpoint; tests use the
  // GetDevToolsServerForTesting() accessor instead. The net sockets require
  // the main thread's MessagePumpType::IO loop, which EventLoop installed
  // above. 4.12a serves /json discovery only; sessions/targets land in 4.12b+.
  {
    base::CommandLine* cmd = base::CommandLine::ForCurrentProcess();
    if (cmd->HasSwitch("remote-debugging-port")) {
      int requested_port = 0;
      base::StringToInt(cmd->GetSwitchValueASCII("remote-debugging-port"),
                        &requested_port);
      std::unique_ptr<DevToolsServer> server =
          DevToolsServer::CreateAndListen(static_cast<uint16_t>(
              requested_port < 0 || requested_port > 65535 ? 0
                                                           : requested_port));
      if (server) {
        const std::string active_port =
            base::NumberToString(server->port()) + "\n" +
            server->browser_guid() + "\n";
        base::WriteFile(base::FilePath(FILE_PATH_LITERAL("DevToolsActivePort")),
                        active_port);
        // Process-lifetime; leak deliberately (same policy as the other
        // host singletons above).
        g_devtools_server = server.release();

        // Route service-worker DevToolsAgents (surfaced at
        // EmbeddedWorker::OnReadyForInspection) to the server, which registers
        // a service-worker CDP target (Phase 4.12c). Injected as a binder
        // because service_worker and devtools are sibling peer targets.
        g_service_worker_context->SetDevToolsAgentBinder(base::BindRepeating(
            [](const std::string& worker_id, const GURL& script_url,
               mojo::PendingRemote<blink::mojom::DevToolsAgent> agent,
               mojo::PendingReceiver<blink::mojom::DevToolsAgentHost>
                   agent_host) {
              g_devtools_server->RegisterWorkerTarget(
                  worker_id, script_url, std::move(agent),
                  std::move(agent_host));
            }));
      }
    }
  }

  // Platform is what Blink consults during init (locale, threading
  // defaults, etc.). Hand it to Blink; from here Blink owns the
  // engine's main thread lifecycle on this thread.
  //
  // Use blink::Initialize(platform, binders, scheduler) — the controller-level
  // entry that installs our real main-thread WebThreadScheduler (so
  // WebThreadScheduler::MainThreadScheduler() and page/frame/agent scheduling
  // work for a main-frame WebView, Phase 4.13a) AND runs InitializeCommon —
  // in particular V8Initializer::InitializeIsolateHolder (gin::IsolateHolder::
  // Initialize) without which any V8 isolate (e.g. a service worker, 4.10d.2)
  // CHECK-fails — plus the main-thread V8 isolate. (Earlier phases used
  // blink::CreateMainThreadAndInitialize, which sets up only a bare main
  // thread with no real scheduler; sufficient for workers, not for a frame.)
  // The BinderMap collects interfaces Blink registers for itself; liberation
  // routes through its own broker, so we leak an empty one and ignore it.
  g_platform = new Platform();
  // V8 ships its startup snapshot as external data (snapshot_blob.bin next
  // to the binary). gin must load it before V8ContextSnapshot::Get-
  // ReferenceTable() (reached via InitializeIsolateHolder below) reads the
  // loaded snapshot type, so do it first.
  gin::V8Initializer::LoadV8Snapshot();
  static base::NoDestructor<mojo::BinderMap> blink_binders;
  blink::Initialize(g_platform, blink_binders.get(), g_event_loop->scheduler());

  // Seed Blink's NetworkStateNotifier. A real renderer is told the initial
  // connectivity by the browser at startup (RenderThreadImpl); the host has no
  // such push, so on_line_initialized / connection_initialized stay false and
  // any code that reads the connection state DCHECK-fails — e.g.
  // HTMLMediaElement's preload heuristics (EffectivePreloadType ->
  // NetworkStateNotifier::ConnectionType), which run whenever a page parses a
  // <video>/<audio> element (common on real sites). Seed a plausible
  // always-online ethernet state so those paths have initialized data.
  blink::WebNetworkStateNotifier::SetOnLine(/*on_line=*/true);
  blink::WebNetworkStateNotifier::SetWebConnection(
      blink::kWebConnectionTypeEthernet, /*max_bandwidth_mbps=*/10.0);

  // Discardable memory allocator. Blink/cc allocate decoded image pixels (and
  // other reclaimable buffers) through base::DiscardableMemoryAllocator::
  // GetInstance(), which CHECK-fails if no instance is set. A real renderer is
  // handed a ClientDiscardableSharedMemoryManager wired to the browser; a
  // single-process host owns the service-side manager directly (the in-process
  // pattern content uses for single-process / viz). Must run after EventLoop
  // installs the main-thread SingleThreadTaskRunner (the manager's ctor
  // registers memory-pressure / task-destruction observers that require it).
  // Process-lifetime; leak deliberately like the other host singletons.
  base::DiscardableMemoryAllocator::SetInstance(
      new discardable_memory::DiscardableSharedMemoryManager());
}

InterfaceBroker* GetInterfaceBrokerForTesting() {
  return g_broker;
}

ServiceWorkerContext* GetServiceWorkerContextForTesting() {
  return g_service_worker_context;
}

IndexedDBContext* GetIndexedDBContextForTesting() {
  return g_indexed_db_context;
}

DevToolsServer* GetDevToolsServerForTesting() {
  return g_devtools_server;
}

}  // namespace liberation
