// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef LIBERATION_HOST_DEVTOOLS_DEVTOOLS_CONSTANTS_H_
#define LIBERATION_HOST_DEVTOOLS_DEVTOOLS_CONSTANTS_H_

namespace liberation::devtools {

// Version metadata reported by both the /json/version HTTP endpoint and the
// Browser.getVersion CDP command. The host tree is upstream Chromium
// 149.0.7827.10; report that lineage. V8-Version / jsVersion are left empty
// in v1 (wiring v8::V8::GetVersion() would pull a heavy v8 header dep into the
// host static library).
inline constexpr char kProductVersion[] = "Liberation/149.0.7827.10";
inline constexpr char kProtocolVersion[] = "1.3";
inline constexpr char kWebKitVersion[] = "537.36";
inline constexpr char kUserAgent[] =
    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) "
    "Liberation/149.0.7827.10";

}  // namespace liberation::devtools

#endif  // LIBERATION_HOST_DEVTOOLS_DEVTOOLS_CONSTANTS_H_
