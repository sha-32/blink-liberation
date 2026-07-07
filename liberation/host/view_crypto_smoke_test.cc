// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.13d backlog: SubtleCrypto (Web Crypto API) segfault (twitter/x.com).
//
// crypto.subtle.digest() (and the rest of SubtleCrypto) calls
// Platform::Current()->Crypto()->Digest() directly. The base blink::Platform
// returns nullptr for Crypto(), and the host never overrode it, so any page that
// touches crypto.subtle SIGSEGV'd on the null deref (subtle_crypto.cc:460). The
// host now returns //components/webcrypto's BoringSSL-backed WebCryptoImpl.
//
// Flow:
//   1. RuntimeInit().
//   2. Commit a static HTML document with a real (tuple) origin (Web Crypto's
//      [SecureContext] needs a potentially-trustworthy origin; https:// is one).
//   3. ExecuteScript an async crypto.subtle.digest('SHA-256', "liberation"),
//      writing the hex digest to document.title.
//   4. Pump the loop (digest resolves on a task + microtask) and assert the
//      title carries the known SHA-256 of "liberation".
//
// Exit 0 == crypto.subtle.digest computed the correct hash (no segfault).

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

namespace {

// sha256("liberation"), lower-case hex.
constexpr char kExpected[] =
    "a4075864ad5e7545961ded67542c023006aa153c26fe681b3374406243f44516";

}  // namespace

int main(int argc, char** argv) {
  base::CommandLine::Init(argc, argv);
  liberation::RuntimeInit();

  liberation::View view;

  base::RunLoop load_loop;
  view.frame_client().set_load_closure(load_loop.QuitClosure());
  view.CommitStaticHtml(GURL("https://crypto-test.liberation/"),
                        "<html><head><title>before</title></head>"
                        "<body><h1>web crypto test</h1></body></html>");
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, load_loop.QuitClosure(), base::Seconds(20));
  load_loop.Run();

  if (!view.frame_client().did_finish_load()) {
    std::cerr << "document did not finish loading\n";
    return 1;
  }

  // crypto.subtle.digest is async (returns a Promise); the IIFE writes the hex
  // digest to document.title when it resolves.
  view.main_frame()->ExecuteScript(
      blink::WebScriptSource(blink::WebString::FromUtf8(
          "(async () => {"
          "  try {"
          "    const enc = new TextEncoder().encode('liberation');"
          "    const buf = await crypto.subtle.digest('SHA-256', enc);"
          "    document.title = 'DIGEST:' + [...new Uint8Array(buf)]"
          "        .map(b => b.toString(16).padStart(2, '0')).join('');"
          "  } catch (e) {"
          "    document.title = 'THREW:' + (e && e.message ? e.message : e);"
          "  }"
          "})();")));

  // Pump until the digest resolves (task + microtask) or a watchdog fires.
  base::RunLoop digest_loop;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, digest_loop.QuitClosure(), base::Seconds(10));
  digest_loop.Run();

  const std::string title = view.main_frame()->GetDocument().Title().Utf8();
  std::cout << "digest result title=\"" << title << "\"\n";

  const std::string expected = std::string("DIGEST:") + kExpected;
  if (title != expected) {
    std::cerr << "crypto.subtle.digest did not return the expected SHA-256\n"
              << "  got:      \"" << title << "\"\n"
              << "  expected: \"" << expected << "\"\n";
    return 1;
  }
  std::cout << "crypto.subtle.digest('SHA-256') computed the correct hash via "
               "the host WebCrypto (no segfault)\n";
  return 0;
}
