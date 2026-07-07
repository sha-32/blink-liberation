// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Shared render-verification helper for the Phase 6 smoke corpus. The Phase 4/5
// drivers classified a presented frame as RENDERED using a variation-only
// heuristic (any non-uniform, mostly-opaque pixel on a sparse grid). That
// passes a flat colored <body> background or a single solid hero box WITHOUT
// any text — it scored textless pages RENDERED for the whole 4.13/5 run.
//
// AnalyzeRender() strengthens that to assert real, glyph-like content:
//   1. estimate the dominant background color,
//   2. count "ink" pixels that differ from the background, and
//   3. count "structured" rows — scanlines with several background->ink runs,
//      the signature of text/structured layout (a flat fill yields 0; a single
//      solid box yields ~1 run per row, so it stays below the bar).
// LooksRendered() folds those into one predicate. The struct is returned so
// callers can log the counts as evidence (verify with real pixels, not a
// boolean).

#ifndef LIBERATION_HOST_RENDER_ASSERT_H_
#define LIBERATION_HOST_RENDER_ASSERT_H_

#include "third_party/skia/include/core/SkColor.h"

class SkBitmap;

namespace liberation {

// Result of analyzing a presented frame. See AnalyzeRender().
struct RenderAnalysis {
  // True if the frame had no pixels (never presented / zero-sized).
  bool empty = true;

  // Estimated dominant (background) color, unpremultiplied.
  SkColor background = SK_ColorTRANSPARENT;

  // Number of pixels sampled (the scan uses a fixed stride, so this is far
  // smaller than width*height).
  int sampled_pixels = 0;

  // Pixels whose color differs from `background` beyond the ink threshold.
  int ink_pixels = 0;

  // Scanlines carrying at least kMinInkRunsPerRow glyph-width background->ink
  // runs — the structural signature of text vs. a flat fill, a single solid box,
  // or a row of wide color bars (whose runs are too long to count as glyphs).
  int structured_rows = 0;
};

// Analyze a composited frame for real rendered content. Cheap: samples on a
// fixed stride, allocates a small histogram for the background estimate.
RenderAnalysis AnalyzeRender(const SkBitmap& frame);

// The verdict over an analysis: true iff the frame shows enough ink AND enough
// structured rows to be real content rather than a flat background or a lone
// solid box. Split from AnalyzeRender() so a caller compositing several times
// can keep the strongest analysis and apply the verdict once. Thresholds live
// here (single source of truth).
bool LooksRendered(const RenderAnalysis& analysis);

// Convenience: AnalyzeRender() + the verdict in one call. The strengthened
// replacement for the old variation-only LooksRendered().
bool LooksRendered(const SkBitmap& frame);

}  // namespace liberation

#endif  // LIBERATION_HOST_RENDER_ASSERT_H_
