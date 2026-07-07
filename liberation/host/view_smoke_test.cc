// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.13a verification driver. Proves the host can stand up a real Blink
// document: RuntimeInit() brings up the engine, then a liberation::View creates
// a WebView + main WebLocalFrame and commits a static HTML document. The driver
// pumps the loop until the frame's DidFinishLoad fires.
//
// This is the FIRST real document in the liberation host (everything before was
// the browser side + workers). Like the first worker boot (4.10d.2), expect
// foundational bring-up to surface one CHECK at a time. Exit 0 == a document
// loaded and the load event fired.

#include <iostream>

#include "base/command_line.h"
#include "base/functional/bind.h"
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

  view.CommitStaticHtml(
      GURL("https://liberation.test/"),
      "<html><head><title>liberation</title>"
      "<script>document.title = 'TAGRAN';</script></head>"
      "<body><h1>hello from blink</h1></body></html>");

  // Safety net: don't wedge the run if the load never completes.
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), base::Seconds(30));
  run_loop.Run();

  if (!view.frame_client().did_finish_load()) {
    std::cerr << "document did not finish loading\n";
    return 1;
  }
  std::cout << "static document loaded; DidFinishLoad fired\n";

  // A parser-driven inline <script> tag must have executed during load.
  const std::string tag_title = view.main_frame()->GetDocument().Title().Utf8();
  if (tag_title != "TAGRAN") {
    std::cerr << "inline <script> did not execute (title=\"" << tag_title
              << "\")\n";
    return 1;
  }
  std::cout << "inline <script> executed during load (title=\"" << tag_title
            << "\")\n";

  // Embedder-injected main-world JS must also run (computes 6*7).
  view.main_frame()->ExecuteScript(
      blink::WebScriptSource(blink::WebString::FromUtf8(
          "document.title = 'JSRAN-' + (6 * 7);")));
  const std::string title = view.main_frame()->GetDocument().Title().Utf8();
  if (title != "JSRAN-42") {
    std::cerr << "injected main-world JS did not run (title=\"" << title
              << "\")\n";
    return 1;
  }
  std::cout << "injected main-world JS executed (title=\"" << title << "\")\n";
  return 0;
}
