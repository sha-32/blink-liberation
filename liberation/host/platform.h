// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_PLATFORM_H_
#define LIBERATION_HOST_PLATFORM_H_

#include <memory>
#include <string>

#include "base/memory/ref_counted_memory.h"
#include "base/memory/scoped_refptr.h"
#include "base/threading/thread.h"
#include "components/webcrypto/webcrypto_impl.h"
#include "third_party/blink/public/platform/platform.h"
#include "third_party/blink/public/platform/web_string.h"

namespace blink {
class WebCrypto;
class WebV8ValueConverter;
}  // namespace blink

namespace base {
class SingleThreadTaskRunner;
}  // namespace base

namespace liberation {

// Project Liberation's blink::Platform implementation. Replaces what
// content::RendererBlinkPlatformImpl did in upstream Chromium, but pared
// down for the option-3 model: single process, Linux x86_64, no
// //content/browser, no //services/*. Most of blink::Platform's ~60
// virtual methods accept the base-class defaults; this class overrides
// only what the engine actually relies on at run time.
//
// Methods land here as init / first-paint / smoke-corpus runs reveal
// what Blink calls in practice. See specs/liberating-blink/PHASES.md
// Phase 4 step 2.
class Platform : public blink::Platform {
 public:
  Platform();
  Platform(const Platform&) = delete;
  Platform& operator=(const Platform&) = delete;
  ~Platform() override;

  // blink::Platform overrides ---------------------------------------------
  blink::WebString DefaultLocale() override;

  // Blink ships its data resources — UA stylesheets (html.css, svg.css,
  // mediaControls.css, ...), inspector assets, etc. — compiled into
  // blink_resources.pak and reaches them through these two hooks (via
  // data_resource_helper.cc -> UncompressResourceAsASCIIString). The base
  // blink::Platform returns empty/null, so without these overrides the host
  // has NO UA stylesheet at all: pages mis-lay-out, and any page that parses
  // an <svg>/<video> trips CSSDefaultStyleSheets::VerifyUniversalRuleCount
  // (the lazily-loaded svg/media-controls sheets come back empty). We serve
  // them from a ui::ResourceBundle loaded in RuntimeInit.
  std::string GetDataResourceString(int resource_id) override;
  base::RefCountedMemory* GetDataResourceBytes(int resource_id) override;

  // A dedicated IO thread. Blink's WorkerInspectorController only binds a
  // worker's DevToolsAgent when GetIOTaskRunner() is non-null (the agent's
  // IO-thread channel delivers interrupt commands like Debugger.pause), so a
  // service worker is inspectable only once this exists (Phase 4.12c). Also
  // the natural home for mojo IO in a real multi-thread setup.
  scoped_refptr<base::SingleThreadTaskRunner> GetIOTaskRunner() const override;

  // SubtleCrypto (Web Crypto API) calls Platform::Current()->Crypto()->Digest()
  // etc. directly; the base returns nullptr, so without this any page that uses
  // crypto.subtle (twitter/x.com, many SPAs) SIGSEGVs on the null deref. Reuse
  // //components/webcrypto's BoringSSL-backed WebCryptoImpl (what the deleted
  // content/child BlinkPlatformImpl held). BoringSSL is already initialized by
  // the host's //net (TLS), so no extra init is needed.
  blink::WebCrypto* Crypto() override;

  // Blink converts a script's V8 completion value to a base::Value through a
  // converter vended here (e.g. PausableScriptExecutor::HandleResults for
  // WebLocalFrame::RequestExecuteScript, which the public API's
  // blink_view_evaluate_script uses to return a result). The base returns
  // nullptr and Blink dereferences it without a null check, so without this any
  // result-returning script eval SIGSEGVs. Returns a converter for the basic
  // JSON-compatible types (bool/int/string/object); reused from Blink's own
  // self-contained test converter.
  std::unique_ptr<blink::WebV8ValueConverter> CreateWebV8ValueConverter()
      override;

 private:
  // Started in the constructor with a base::MessagePumpType::IO loop.
  std::unique_ptr<base::Thread> io_thread_;

  // Threadsafe; forwards to the synchronous BoringSSL implementation.
  webcrypto::WebCryptoImpl web_crypto_;
};

}  // namespace liberation

#endif  // LIBERATION_HOST_PLATFORM_H_
