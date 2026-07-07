// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/platform.h"

#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "base/check.h"
#include "base/logging.h"
#include "base/memory/raw_ptr.h"
#include "base/message_loop/message_pump_type.h"
#include "base/notreached.h"
#include "base/task/single_thread_task_runner.h"
#include "base/values.h"
#include "third_party/blink/public/platform/web_crypto.h"
#include "third_party/blink/public/platform/web_v8_value_converter.h"
#include "ui/base/resource/resource_bundle.h"
#include "v8/include/v8.h"

namespace liberation {

namespace {

// A WebV8ValueConverter for the JSON-compatible value types the public API's
// script-eval path needs (bool, int, string, and plain objects). Forked
// verbatim from Blink's self-contained V8ValueConverterForTest
// (third_party/blink/renderer/platform/testing/testing_platform_support.cc) —
// it uses only public V8 + base::Value, so the host can reuse it directly. The
// liberation host has no //content/renderer V8ValueConverterImpl to fall back
// on. Doubles/null/array round-tripping is intentionally unsupported (returns
// nullptr, which the caller treats like JSON.stringify skipping a value).
class HostV8ValueConverter final : public blink::WebV8ValueConverter {
 public:
  void SetDateAllowed(bool val) override {}
  void SetRegExpAllowed(bool val) override {}

  v8::Local<v8::Value> ToV8Value(base::ValueView value,
                                 v8::Local<v8::Context> context) override {
    struct Visitor {
      raw_ptr<const HostV8ValueConverter> converter;
      raw_ptr<v8::Isolate> isolate;
      v8::Local<v8::Object> creation_context;

      v8::Local<v8::Value> operator()(std::monostate value) {
        return v8::Null(isolate);
      }
      v8::Local<v8::Value> operator()(bool value) {
        return v8::Boolean::New(isolate, value);
      }
      v8::Local<v8::Value> operator()(int value) {
        return v8::Integer::New(isolate, value);
      }
      v8::Local<v8::Value> operator()(double value) {
        return v8::Number::New(isolate, value);
      }
      v8::Local<v8::Value> operator()(std::string_view value) {
        return v8::String::NewFromUtf8(isolate, value.data(),
                                       v8::NewStringType::kNormal,
                                       value.length())
            .ToLocalChecked();
      }
      v8::Local<v8::Value> operator()(const base::Value::BlobStorage& value) {
        NOTREACHED();
      }
      v8::Local<v8::Value> operator()(const base::DictValue& value) {
        NOTREACHED();
      }
      v8::Local<v8::Value> operator()(const base::ListValue& value) {
        NOTREACHED();
      }
    };

    return value.Visit(Visitor{.converter = this,
                               .isolate = v8::Isolate::GetCurrent(),
                               .creation_context = context->Global()});
  }

  std::unique_ptr<base::Value> FromV8Value(
      v8::Local<v8::Value> val,
      v8::Local<v8::Context> context) override {
    CHECK(!val.IsEmpty());

    v8::Context::Scope context_scope(context);
    auto* isolate = v8::Isolate::GetCurrent();
    v8::HandleScope handle_scope(isolate);

    if (val->IsBoolean()) {
      return std::make_unique<base::Value>(
          base::Value(val->ToBoolean(isolate)->Value()));
    }
    if (val->IsInt32()) {
      return std::make_unique<base::Value>(
          base::Value(val.As<v8::Int32>()->Value()));
    }
    if (val->IsString()) {
      v8::String::Utf8Value utf8(isolate, val);
      return std::make_unique<base::Value>(
          base::Value(std::string(*utf8, utf8.length())));
    }
    if (val->IsObject()) {
      v8::Local<v8::Object> val_obj = val.As<v8::Object>();
      base::DictValue result;
      v8::Local<v8::Array> property_names;
      if (!val_obj->GetOwnPropertyNames(isolate->GetCurrentContext())
               .ToLocal(&property_names)) {
        return std::make_unique<base::Value>(std::move(result));
      }
      for (uint32_t i = 0; i < property_names->Length(); ++i) {
        v8::Local<v8::Value> key =
            property_names->Get(isolate->GetCurrentContext(), i)
                .ToLocalChecked();
        if (!key->IsString() && !key->IsNumber()) {
          NOTREACHED() << "Key is neither a string nor a number";
        }
        v8::String::Utf8Value name_utf8(isolate, key);
        v8::TryCatch try_catch(isolate);
        v8::Local<v8::Value> child_v8;
        v8::MaybeLocal<v8::Value> maybe_child =
            val_obj->Get(isolate->GetCurrentContext(), key);
        if (try_catch.HasCaught() || !maybe_child.ToLocal(&child_v8)) {
          LOG(WARNING) << "Getter for property " << *name_utf8
                       << " threw an exception.";
          child_v8 = v8::Null(isolate);
        }
        std::unique_ptr<base::Value> child = FromV8Value(child_v8, context);
        if (!child) {
          // JSON.stringify skips properties whose values don't serialize.
          continue;
        }
        result.Set(std::string(*name_utf8, name_utf8.length()),
                   std::move(*child));
      }
      return std::make_unique<base::Value>(std::move(result));
    }
    return nullptr;
  }
};

}  // namespace

Platform::Platform() : io_thread_(std::make_unique<base::Thread>("liberation_io")) {
  base::Thread::Options options;
  options.message_pump_type = base::MessagePumpType::IO;
  CHECK(io_thread_->StartWithOptions(std::move(options)));
}

Platform::~Platform() = default;

blink::WebString Platform::DefaultLocale() {
  // TODO(liberation): derive from $LANG / ICU. Constant for now so any
  // engine code that consults the locale during init has something
  // stable to read.
  return blink::WebString::FromUtf8("en-US");
}

scoped_refptr<base::SingleThreadTaskRunner> Platform::GetIOTaskRunner() const {
  return io_thread_->task_runner();
}

blink::WebCrypto* Platform::Crypto() {
  return &web_crypto_;
}

std::unique_ptr<blink::WebV8ValueConverter>
Platform::CreateWebV8ValueConverter() {
  return std::make_unique<HostV8ValueConverter>();
}

std::string Platform::GetDataResourceString(int resource_id) {
  // RuntimeInit loads blink_resources.pak into the shared ResourceBundle.
  // LoadDataResourceString decompresses gzip/brotli automatically, matching
  // this hook's contract. If the bundle failed to load (no instance), fall
  // back to empty — the caller (UA-sheet parse) then behaves as before.
  if (!ui::ResourceBundle::HasSharedInstance()) {
    return std::string();
  }
  return ui::ResourceBundle::GetSharedInstance().LoadDataResourceString(
      resource_id);
}

base::RefCountedMemory* Platform::GetDataResourceBytes(int resource_id) {
  if (!ui::ResourceBundle::HasSharedInstance()) {
    return nullptr;
  }
  return ui::ResourceBundle::GetSharedInstance().LoadDataResourceBytes(
      resource_id);
}

}  // namespace liberation
