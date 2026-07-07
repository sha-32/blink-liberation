// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "liberation/host/render_assert.h"

#include <cstdlib>
#include <unordered_map>

#include "third_party/skia/include/core/SkBitmap.h"

namespace liberation {

namespace {

// Sampling strides. The background estimate is coarse (it only needs the
// dominant flat color); ink/structure scans are finer so a single text line
// still registers, but stay strided so a full-frame scan is cheap.
constexpr int kBackgroundStride = 8;
constexpr int kScanStride = 2;

// A pixel is "ink" if the sum of its per-channel distances from the background
// exceeds this. ~96 ignores antialiasing fringe and JPEG noise but catches any
// real glyph/border against its background (e.g. white-on-blue sums to ~459,
// black-on-white to ~765).
constexpr int kInkThreshold = 96;

// A scanline counts as "structured" if it contains at least this many separate
// glyph-width background->ink runs. Text crosses many glyphs per line (tens of
// runs); a flat fill has 0; a single solid box has 1. Set above 1 so a lone box,
// a horizontal rule, or a single border does not qualify.
constexpr int kMinInkRunsPerRow = 4;

// A background->ink run only counts toward a row's structure if it is glyph-
// width: at most this many samples long. Text strokes are short runs (a few px);
// a solid color bar or box is one long run. At kScanStride=2, 12 samples ~= 24 px
// — wide enough to admit bold/large display glyphs, narrow enough to exclude
// solid fills. This is what separates a row of text from a row of >=4 solid
// color bars: both have many background->ink transitions, but only text's runs
// are short. (Without it, a textless page of color bars scored RENDERED.)
constexpr int kMaxGlyphRunSamples = 12;

// Verdict thresholds for LooksRendered(). A single default-size heading
// (~10 glyphs) clears both: a few hundred ink pixels at kScanStride, and a
// dozen-ish structured rows.
constexpr int kMinInkPixels = 150;
constexpr int kMinStructuredRows = 3;

int ChannelDistance(SkColor a, SkColor b) {
  return std::abs(static_cast<int>(SkColorGetR(a)) -
                  static_cast<int>(SkColorGetR(b))) +
         std::abs(static_cast<int>(SkColorGetG(a)) -
                  static_cast<int>(SkColorGetG(b))) +
         std::abs(static_cast<int>(SkColorGetB(a)) -
                  static_cast<int>(SkColorGetB(b)));
}

// Most-frequent color over a coarse grid. Text and chrome are a small fraction
// of a page, so the mode is the background of the largest flat region.
SkColor EstimateBackground(const SkBitmap& frame) {
  std::unordered_map<SkColor, int> histogram;
  SkColor best = frame.getColor(0, 0);
  int best_count = 0;
  for (int y = 0; y < frame.height(); y += kBackgroundStride) {
    for (int x = 0; x < frame.width(); x += kBackgroundStride) {
      const SkColor c = frame.getColor(x, y);
      const int count = ++histogram[c];
      if (count > best_count) {
        best_count = count;
        best = c;
      }
    }
  }
  return best;
}

}  // namespace

RenderAnalysis AnalyzeRender(const SkBitmap& frame) {
  RenderAnalysis result;
  if (frame.empty() || frame.width() == 0 || frame.height() == 0) {
    return result;
  }
  result.empty = false;
  result.background = EstimateBackground(frame);

  for (int y = 0; y < frame.height(); y += kScanStride) {
    int glyph_runs = 0;
    int run_len = 0;  // length, in samples, of the current background->ink run
    for (int x = 0; x < frame.width(); x += kScanStride) {
      ++result.sampled_pixels;
      const SkColor c = frame.getColor(x, y);
      const bool ink = ChannelDistance(c, result.background) > kInkThreshold;
      if (ink) {
        ++result.ink_pixels;
        ++run_len;
      } else {
        // A run just ended. Count it only if it was glyph-width — a long run is
        // a solid bar/box, not text.
        if (run_len > 0 && run_len <= kMaxGlyphRunSamples) {
          ++glyph_runs;
        }
        run_len = 0;
      }
    }
    // Close a run that reached the row's right edge.
    if (run_len > 0 && run_len <= kMaxGlyphRunSamples) {
      ++glyph_runs;
    }
    if (glyph_runs >= kMinInkRunsPerRow) {
      ++result.structured_rows;
    }
  }
  return result;
}

bool LooksRendered(const RenderAnalysis& analysis) {
  return !analysis.empty && analysis.ink_pixels >= kMinInkPixels &&
         analysis.structured_rows >= kMinStructuredRows;
}

bool LooksRendered(const SkBitmap& frame) {
  return LooksRendered(AnalyzeRender(frame));
}

}  // namespace liberation
