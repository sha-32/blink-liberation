// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.13d backlog: URL.createObjectURL deadlock (theguardian).
//
// URL.createObjectURL() calls BlobURLStore::Register(), a [Sync] mojom method
// the renderer reaches as a navigation-ASSOCIATED interface via
// WebLocalFrameClient::GetRemoteNavigationAssociatedInterfaces(). With no host
// implementation, the empty provider drops the receiver, the sync reply never
// comes, and the main thread wedges in SyncWatch (the corpus "theguardian
// timeout"). Even a real same-thread channel deadlocks: Mojo will not dispatch
// the async GetAssociatedInterface bind while the main thread blocks on the
// sync Register.
//
// The fix: LocalFrameClient's nav-associated provider binds BlobURLStore
// SYNCHRONOUSLY, in the renderer's GetInterface call stack (via a small blink
// fork patch — the liberation binder seam), before the renderer issues Register.
// The receiver has a [Sync] method, so it self-registers for same-thread sync
// servicing and the renderer's own SyncWatch dispatches Register inline. See
// liberation/host/view/navigation_associated_interfaces.h.
//
// Flow:
//   1. RuntimeInit().
//   2. Commit a static HTML document with a real (tuple) origin.
//   3. ExecuteScript URL.createObjectURL(new Blob([...])) — a SYNCHRONOUS call.
//      If the channel deadlocks, this never returns and the process hangs
//      (caught as a test timeout). If it works, document.title carries the
//      resulting blob: URL.
//   4. Assert a "blob:" URL came back.
//
// Exit 0 == createObjectURL's [Sync] BlobURLStore::Register round-tripped
// through the host IO thread without deadlocking the main thread.

#include <iostream>
#include <string>

#include "base/command_line.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "liberation/host/runtime_init.h"
#include "liberation/host/view/view.h"
#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/public/web/web_document.h"
#include "third_party/blink/public/web/web_local_frame.h"
#include "third_party/blink/public/web/web_script_source.h"
#include "url/gurl.h"

int main(int argc, char** argv) {
  base::CommandLine::Init(argc, argv);
  liberation::RuntimeInit();

  liberation::View view;

  base::RunLoop run_loop;
  view.frame_client().set_load_closure(run_loop.QuitClosure());

  // A document with a real tuple origin (createObjectURL needs a security
  // origin to mint a blob: URL). Static commit — no network needed.
  view.CommitStaticHtml(GURL("https://blob-test.liberation/"),
                        "<html><head><title>before</title></head>"
                        "<body><h1>blob url test</h1></body></html>");

  // Pump until the document has committed and finished loading; only then is the
  // main-world V8 context ready for ExecuteScript.
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), base::Seconds(20));
  run_loop.Run();

  if (!view.frame_client().did_finish_load()) {
    std::cerr << "document did not finish loading\n";
    return 1;
  }

  // The crux: a synchronous createObjectURL. Reaching here at all (rather than
  // hanging) is the proof the [Sync] Register was serviced.
  view.main_frame()->ExecuteScript(
      blink::WebScriptSource(blink::WebString::FromUtf8(
          "try {"
          "  var u = URL.createObjectURL(new Blob(['liberation']));"
          "  document.title = (typeof u === 'string' && "
          "      u.indexOf('blob:') === 0) ? ('BLOBOK:' + u) : ('BADURL:' + u);"
          "} catch (e) {"
          "  document.title = 'THREW:' + (e && e.message ? e.message : e);"
          "}")));

  const std::string title = view.main_frame()->GetDocument().Title().Utf8();
  std::cout << "createObjectURL result title=\"" << title << "\"\n";

  if (title.rfind("BLOBOK:", 0) != 0) {
    std::cerr << "URL.createObjectURL did not return a blob: URL (title=\""
              << title << "\")\n";
    return 1;
  }
  std::cout << "URL.createObjectURL serviced the [Sync] BlobURLStore::Register "
               "in-stack (no main-thread deadlock)\n";
  return 0;
}
