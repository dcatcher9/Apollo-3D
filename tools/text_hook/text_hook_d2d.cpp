// SPDX-License-Identifier: GPL-3.0-only
/**
 * @file tools/text_hook/text_hook_d2d.cpp
 * @brief The Direct2D part of the text helper.
 *
 * It patches the text-drawing slots of the Direct2D render-target vtables, repeats each text
 * draw of the application on a render target of its own that draws into the published picture,
 * and forwards the call unchanged. A frame that only draws the text of the frame before again is
 * compared with it instead, and costs the application next to nothing.
 */
#include "text_hook_core.h"

#include <cstring>
#include <d2d1.h>
#include <d2d1_1.h>
#include <dwrite_2.h>

namespace sunshine_text_hook::helper::d2d {
  namespace {
    constexpr unsigned slot_draw_text = 27u;  // ID2D1RenderTarget::DrawText
    constexpr unsigned slot_draw_text_layout = 28u;  // ID2D1RenderTarget::DrawTextLayout
    constexpr unsigned slot_draw_glyph_run = 29u;  // ID2D1RenderTarget::DrawGlyphRun
    constexpr unsigned slot_clear = 47u;  // ID2D1RenderTarget::Clear
    constexpr unsigned slot_end_draw = 49u;  // ID2D1RenderTarget::EndDraw
    constexpr unsigned max_patched_vtables = 32u;
    constexpr unsigned max_boxes = 512u;
    /// A box drawn over one of an earlier batch that is older than this is new text replacing
    /// old text; a younger one is another pass over the same text.
    constexpr std::uint64_t replace_after_ms = 100u;
    /// The application draws its text with Direct2D until none has been drawn on the picture for
    /// this long. Only then is a render target smaller than the picture taken for the new one,
    /// and do the other parts follow the application's text again.
    constexpr std::uint64_t rebind_after_ms = 2000u;
    /// Text drawn fainter than this is not on screen: a layout pass, or the first step of a fade.
    constexpr float least_visible_alpha = 1.0f / 16.0f;
    /// How many text draws of one frame are kept for comparison, and the room for their glyph
    /// runs. Past either, every draw is repeated on the picture, as all once were.
    constexpr unsigned max_frame_draws = 4096u;
    constexpr std::uint32_t frame_pool_bytes = 1u << 20u;

    /** One drawn piece of text, in pixels of the picture. Half-open. */
    struct box_t {
      float left, top, right, bottom;
    };

    struct tracked_box_t {
      box_t box;
      std::uint64_t first_tick;
      std::uint32_t batch;
    };

    enum class kind_e : std::uint8_t {
      text,  ///< A string, repeated from the helper's own layout of it.
      glyph_run,
      line,  ///< The rectangle of an underline or a strikethrough.
    };

    /** One text draw of the application: what it drew, and the state it drew it in. */
    struct draw_t {
      kind_e kind;
      bool have_box;
      box_t box;  ///< Where it landed, in pixels of the picture.
      std::uint64_t signature;
      std::uint32_t pool_mark;  ///< Where the frame's pool stood before this draw's own data.
      D2D1_MATRIX_3X2_F transform;
      FLOAT dpi_x, dpi_y;
      D2D1_TEXT_ANTIALIAS_MODE antialias;
      D2D1_COLOR_F colour;
      D2D1_DRAW_TEXT_OPTIONS options;
      DWRITE_MEASURING_MODE mode;
      D2D1_POINT_2F origin;  ///< A glyph run's baseline.
      DWRITE_GLYPH_RUN run;
      D2D1_RECT_F rect;  ///< A string's, or a line itself.
      const WCHAR *string;
      UINT32 length;
      IDWriteTextFormat *format;
      /// The helper's own layout of the string as it was drawn, made when the draw was measured.
      /// The draw is repeated from it, since the application may change its format, or release
      /// it, at any time after the draw.
      IDWriteTextLayout *own_layout;
    };

    using draw_text_fn = void(STDMETHODCALLTYPE *)(ID2D1RenderTarget *, const WCHAR *, UINT32, IDWriteTextFormat *, const D2D1_RECT_F *, ID2D1Brush *, D2D1_DRAW_TEXT_OPTIONS, DWRITE_MEASURING_MODE);
    using draw_text_layout_fn = void(STDMETHODCALLTYPE *)(ID2D1RenderTarget *, D2D1_POINT_2F, IDWriteTextLayout *, ID2D1Brush *, D2D1_DRAW_TEXT_OPTIONS);
    using draw_glyph_run_fn = void(STDMETHODCALLTYPE *)(ID2D1RenderTarget *, D2D1_POINT_2F, const DWRITE_GLYPH_RUN *, ID2D1Brush *, DWRITE_MEASURING_MODE);
    using clear_fn = void(STDMETHODCALLTYPE *)(ID2D1RenderTarget *, const D2D1_COLOR_F *);
    using end_draw_fn = HRESULT(STDMETHODCALLTYPE *)(ID2D1RenderTarget *, D2D1_TAG *, D2D1_TAG *);

    // Unlike the text functions, Clear and EndDraw may differ between render target classes, so
    // each patched vtable keeps its own originals.
    struct patched_vtable_t {
      void **vtable;
      clear_fn clear;
      end_draw_fn end_draw;
    };
    patched_vtable_t patched_vtables[max_patched_vtables];
    unsigned patched_vtable_count = 0u;
    draw_text_fn original_draw_text = nullptr;
    draw_text_layout_fn original_draw_text_layout = nullptr;
    draw_glyph_run_fn original_draw_glyph_run = nullptr;
    bool install_settled = false;  ///< Hooked, or found impossible: nothing more to try.

    ID2D1Factory *own_factory = nullptr;
    IDWriteFactory *own_dwrite = nullptr;
    // The helper's own picture of the text, and the render target that draws on it.
    HDC own_dc = nullptr;
    HBITMAP own_bitmap = nullptr;
    surface_t own;
    ID2D1DCRenderTarget *own_target = nullptr;
    ID2D1SolidColorBrush *own_brush = nullptr;
    bool own_drawing = false;  ///< `own_target` is between its BeginDraw and EndDraw.

    volatile bool drawing = false;  ///< Text was drawn on the picture within `rebind_after_ms`.
    // The render target the application last drew text on, and the bitmap that target drew on
    // then: a device context draws on whichever bitmap is set. Compared only, never used.
    ID2D1RenderTarget *text_target = nullptr;
    const void *text_bitmap = nullptr;
    tracked_box_t boxes[max_boxes];
    std::uint32_t box_count = 0u;
    // A batch is the text published together: an application draws a line as hundreds of calls
    // inside one BeginDraw and EndDraw of its own, and the helper's render target follows that
    // with one BeginDraw, and one publication when the application ends its drawing. Ending and
    // publishing for every call cost about a millisecond each, which stalled the application
    // for the length of a line.
    std::uint32_t batch = 1u;
    bool batch_open = false;  ///< The helper's picture has changed since it was published.
    unsigned batch_draws = 0u;  ///< Text draws repeated in the open batch.
    std::uint32_t published_top = 0u, published_bottom = 0u;  ///< The text rows last published.
    std::uint64_t batch_tick = 0u;
    std::uint64_t last_draw_tick = 0u;  ///< The latest text draw on the picture.

    // The text draws the helper's picture is made of, in order, each with its own copy of what
    // it drew. Most applications wipe their surface and draw the same text again for every frame
    // they show. While the picture is exactly these draws (`frame_exact`), such a frame is only
    // compared with them, draw by draw, and nothing is drawn or published for it: repeating
    // every draw took a busy application several times its own frame time.
    draw_t frame[max_frame_draws];
    unsigned frame_count = 0u;
    std::uint8_t *frame_pool = nullptr;
    std::uint32_t frame_pool_used = 0u;
    bool frame_exact = false;
    bool matching = false;  ///< The surface was wiped: draws are being compared with the frame.
    unsigned match_index = 0u;  ///< How many of the frame's draws have been drawn again.
    bool match_ended = false;  ///< The application ended its drawing before all were.
    std::uint64_t match_ended_tick = 0u;
    // For the diagnostic log.
    unsigned draws_seen = 0u, draws_compared = 0u, frames_repeated = 0u, frames_redone = 0u;
    std::uint64_t counted_tick = 0u;

    std::uint64_t mix(std::uint64_t hash, const void *data, const std::size_t bytes) {
      const auto *byte = static_cast<const std::uint8_t *>(data);
      for (std::size_t index = 0u; index < bytes; ++index) {
        hash = (hash ^ byte[index]) * 1099511628211ull;
      }
      return hash;
    }

    template<class T>
    std::uint64_t mix_value(const std::uint64_t hash, const T &value) {
      return mix(hash, &value, sizeof(value));
    }

    void release_kept(const draw_t &draw) {
      if (draw.kind == kind_e::text) {
        draw.own_layout->Release();
      } else if (draw.kind == kind_e::glyph_run && draw.run.fontFace) {
        draw.run.fontFace->Release();
      }
    }

    /** Keep only the first `count` draws of the frame. */
    void truncate_frame(const unsigned count) {
      if (count >= frame_count) {
        return;
      }
      for (unsigned index = count; index < frame_count; ++index) {
        release_kept(frame[index]);
      }
      frame_pool_used = frame[count].pool_mark;
      frame_count = count;
    }

    /** The picture is no longer known draw by draw. */
    void forget_frame() {
      truncate_frame(0u);
      frame_pool_used = 0u;
      frame_exact = false;
      matching = false;
    }

    /** Room in the frame's pool, aligned for anything kept there. Null when it is full. */
    void *pool_room(const std::size_t bytes) {
      const std::uint32_t start = (frame_pool_used + 7u) & ~7u;
      if (!frame_pool || bytes > frame_pool_bytes || start > frame_pool_bytes - bytes) {
        return nullptr;
      }
      frame_pool_used = start + static_cast<std::uint32_t>(bytes);
      return frame_pool + start;
    }

    /**
     * Keep a draw that was just repeated on the picture, with its own copy of what it drew.
     * False where it is not kept: the draw's own layout is then the caller's to release.
     */
    bool keep(const draw_t &draw) {
      if (!frame_exact) {
        return false;
      }
      if (!frame_pool) {
        frame_pool = static_cast<std::uint8_t *>(HeapAlloc(GetProcessHeap(), 0u, frame_pool_bytes));
      }
      draw_t kept = draw;
      kept.pool_mark = frame_pool_used;
      bool room = frame_count < max_frame_draws && frame_pool;
      if (room && draw.kind == kind_e::text) {
        // The layout holds the string and the format as they were.
        room = draw.own_layout != nullptr;
        kept.string = nullptr;
        kept.format = nullptr;
      } else if (room && draw.kind == kind_e::glyph_run) {
        const std::size_t count = draw.run.glyphCount;
        auto *indices = draw.run.glyphIndices ? static_cast<UINT16 *>(pool_room(count * sizeof(UINT16))) : nullptr;
        auto *advances = draw.run.glyphAdvances ? static_cast<FLOAT *>(pool_room(count * sizeof(FLOAT))) : nullptr;
        auto *offsets = draw.run.glyphOffsets ? static_cast<DWRITE_GLYPH_OFFSET *>(pool_room(count * sizeof(DWRITE_GLYPH_OFFSET))) : nullptr;
        room = indices && (advances || !draw.run.glyphAdvances) && (offsets || !draw.run.glyphOffsets);
        if (room) {
          std::memcpy(indices, draw.run.glyphIndices, count * sizeof(UINT16));
          if (advances) {
            std::memcpy(advances, draw.run.glyphAdvances, count * sizeof(FLOAT));
          }
          if (offsets) {
            std::memcpy(offsets, draw.run.glyphOffsets, count * sizeof(DWRITE_GLYPH_OFFSET));
          }
          kept.run.glyphIndices = indices;
          kept.run.glyphAdvances = advances;
          kept.run.glyphOffsets = offsets;
        }
      }
      if (!room) {
        // More than is kept for one frame: every draw is repeated again from here on.
        forget_frame();
        return false;
      }
      // The application may release it at once; the kept draw may be repeated much later.
      if (kept.kind == kind_e::glyph_run && kept.run.fontFace) {
        kept.run.fontFace->AddRef();
      }
      frame[frame_count++] = kept;
      return true;
    }

    const patched_vtable_t *originals_of(ID2D1RenderTarget *self) {
      void **vtable = *reinterpret_cast<void ***>(self);
      for (unsigned index = 0u; index < patched_vtable_count; ++index) {
        if (patched_vtables[index].vtable == vtable) {
          return &patched_vtables[index];
        }
      }
      return nullptr;
    }

    D2D1_RENDER_TARGET_PROPERTIES own_properties() {
      return {
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED},
        96.0f, 96.0f, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT,
      };
    }

    float overlap_fraction(const box_t &a, const box_t &b) {
      const float w = min_of(a.right, b.right) - max_of(a.left, b.left);
      const float h = min_of(a.bottom, b.bottom) - max_of(a.top, b.top);
      if (w <= 0.0f || h <= 0.0f) {
        return 0.0f;
      }
      const float smaller = min_of((a.right - a.left) * (a.bottom - a.top), (b.right - b.left) * (b.bottom - b.top));
      return smaller > 0.0f ? w * h / smaller : 0.0f;
    }

    /** The bitmap a render target draws on now, where it is one that can be given another. */
    const void *bitmap_of(ID2D1RenderTarget *target) {
      ID2D1DeviceContext *context = nullptr;
      ID2D1Image *image = nullptr;
      if (SUCCEEDED(target->QueryInterface(__uuidof(ID2D1DeviceContext), reinterpret_cast<void **>(&context))) && context) {
        context->GetTarget(&image);
        if (image) {
          image->Release();
        }
        context->Release();
      }
      return image;
    }

    void release_own() {
      if (own_brush) {
        own_brush->Release();
        own_brush = nullptr;
      }
      if (own_target) {
        own_target->Release();
        own_target = nullptr;
      }
      if (own_dc) {
        DeleteDC(own_dc);
        own_dc = nullptr;
      }
      if (own_bitmap) {
        DeleteObject(own_bitmap);
        own_bitmap = nullptr;
      }
      own = {};
      own_drawing = false;
    }

    /** Finish the helper's drawing and publish everything recorded since the batch began. */
    void flush_batch() {
      if (!batch_open) {
        return;
      }
      batch_open = false;
      bool drawn = true;
      if (own_drawing && own_target) {
        enter_call();
        drawn = SUCCEEDED(own_target->EndDraw());
        leave_call();
      }
      own_drawing = false;
      if (!drawn) {
        // Nobody knows what of the batch is on the picture. The next text begins a new one.
        log_line("Direct2D: text could not be repeated");
        publish(own, 0u, 0u, source_unsure, 0u, 0u, nullptr);
        forget_frame();
        release_own();
        box_count = 0u;
        return;
      }
      // The rows around every box, and two more: an outline pass and antialiasing reach just
      // past the measured text.
      float top = 1e30f, bottom = -1e30f;
      for (std::uint32_t index = 0u; index < box_count; ++index) {
        top = min_of(top, boxes[index].box.top);
        bottom = max_of(bottom, boxes[index].box.bottom);
      }
      std::uint32_t first = 0u, end = 0u;
      if (bottom > top && bottom > 0.0f && top < static_cast<float>(own.height)) {
        const float clipped_top = max_of(top - 2.0f, 0.0f);
        const float clipped_end = min_of(bottom + 3.0f, static_cast<float>(own.height));
        first = static_cast<std::uint32_t>(clipped_top);
        end = static_cast<std::uint32_t>(clipped_end);
      }
      // The rows that held text before are published too: that text may be gone from them.
      const bool text = end > first, before = published_bottom > published_top;
      publish(own, text && before ? min_of(first, published_top) : text ? first : published_top, max_of(end, published_bottom), source_direct2d, first, end, nullptr);
      published_top = text ? first : 0u;
      published_bottom = text ? end : 0u;
      ++batch;
      batch_draws = 0u;
    }

    bool fits(const D2D1_SIZE_U size) {
      return own.pixels && size.width == own.width && size.height == own.height;
    }

    /** Whether text on a render target of this size belongs in the picture: see bind(). */
    bool takes(const D2D1_SIZE_U size) {
      if (size.width == 0u || size.height == 0u || size.width > max_surface_extent || size.height > max_surface_extent) {
        return false;
      }
      return fits(size) || !own.pixels || !drawing || static_cast<std::uint64_t>(size.width) * size.height >= static_cast<std::uint64_t>(own.width) * own.height;
    }

    /**
     * Make the helper's picture the one of a render target of this size. An application may
     * also draw text on smaller targets of its own, which are not its picture; following each in
     * turn would rebuild the picture at every draw.
     */
    bool bind(const D2D1_SIZE_U size) {
      if (fits(size)) {
        return true;
      }
      if (!takes(size)) {
        return false;
      }
      // The helper's render target must not be mid-draw when its picture is replaced.
      flush_batch();
      forget_frame();
      release_own();
      box_count = 0u;
      BITMAPINFO info {};
      info.bmiHeader.biSize = sizeof(info.bmiHeader);
      info.bmiHeader.biWidth = static_cast<LONG>(size.width);
      info.bmiHeader.biHeight = -static_cast<LONG>(size.height);  // top row first
      info.bmiHeader.biPlanes = 1;
      info.bmiHeader.biBitCount = 32;
      info.bmiHeader.biCompression = BI_RGB;
      void *bits = nullptr;
      own_dc = CreateCompatibleDC(nullptr);
      own_bitmap = own_dc ? CreateDIBSection(own_dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0u) : nullptr;
      const RECT bounds {0, 0, static_cast<LONG>(size.width), static_cast<LONG>(size.height)};
      const auto properties = own_properties();
      enter_call();
      const bool created = own_bitmap && bits && SelectObject(own_dc, own_bitmap) && own_factory &&
                           SUCCEEDED(own_factory->CreateDCRenderTarget(&properties, &own_target)) && own_target &&
                           SUCCEEDED(own_target->BindDC(own_dc, &bounds)) &&
                           SUCCEEDED(own_target->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &own_brush));
      leave_call();
      if (!created) {
        log_line("Direct2D render target %ux%u unavailable", size.width, size.height);
        release_own();
        return false;
      }
      own = {size.width, size.height, static_cast<const std::uint32_t *>(bits)};
      published_top = published_bottom = 0u;
      frame_exact = true;  // an empty picture and no draws
      return true;
    }

    /** True when `box` lies over text of an earlier batch that has been there for a while. */
    bool replaces_older(const box_t &box, const std::uint64_t tick) {
      for (std::uint32_t index = 0u; index < box_count; ++index) {
        const auto &existing = boxes[index];
        if (existing.batch != batch && tick - existing.first_tick > replace_after_ms && overlap_fraction(existing.box, box) >= 0.5f) {
          return true;
        }
      }
      return false;
    }

    /**
     * Record one drawn piece. An outline is drawn as several passes one pixel apart, which
     * overlap each other at once and are merged.
     */
    void record(const box_t &box, const std::uint64_t tick) {
      for (std::uint32_t index = 0u; index < box_count; ++index) {
        auto &existing = boxes[index].box;
        // Past the limit everything joins the last box: only the rows around all of them count.
        if (overlap_fraction(existing, box) >= 0.5f || (box_count == max_boxes && index + 1u == box_count)) {
          existing = {min_of(existing.left, box.left), min_of(existing.top, box.top), max_of(existing.right, box.right), max_of(existing.bottom, box.bottom)};
          return;
        }
      }
      boxes[box_count++] = {box, tick, batch};
    }

    /**
     * The text of earlier batches is gone: new text was drawn over it, the only signal there is.
     * Remove it from the picture, which is mid-draw, and keep what this batch already drew.
     */
    void retire_older() {
      std::uint32_t kept = 0u;
      own_target->SetDpi(96.0f, 96.0f);
      own_target->SetTransform(D2D1::Matrix3x2F::Identity());
      if (batch_draws == 0u) {
        own_target->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        truncate_frame(0u);
        frame_exact = true;
      } else {
        // Parts of the picture are wiped below: it is no longer the kept draws.
        forget_frame();
      }
      for (std::uint32_t index = 0u; index < box_count; ++index) {
        const auto &existing = boxes[index];
        if (existing.batch == batch) {
          boxes[kept++] = existing;
        } else if (batch_draws != 0u) {
          const auto &old = existing.box;
          own_target->PushAxisAlignedClip(D2D1::RectF(old.left - 2.0f, old.top - 2.0f, old.right + 2.0f, old.bottom + 2.0f), D2D1_ANTIALIAS_MODE_ALIASED);
          own_target->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
          own_target->PopAxisAlignedClip();
        }
      }
      box_count = kept;
    }

    /** The rectangle of a glyph run from its font's metrics: there is no layout to measure. */
    bool glyph_run_box(const D2D1_POINT_2F baseline, const DWRITE_GLYPH_RUN &run, box_t &box) {
      if (!run.fontFace || run.glyphCount == 0u || !(run.fontEmSize > 0.0f)) {
        return false;
      }
      DWRITE_FONT_METRICS metrics {};
      run.fontFace->GetMetrics(&metrics);
      if (metrics.designUnitsPerEm == 0u) {
        return false;
      }
      const float scale = run.fontEmSize / static_cast<float>(metrics.designUnitsPerEm);
      float advance = 0.0f;
      if (run.glyphAdvances) {
        for (UINT32 index = 0u; index < run.glyphCount; ++index) {
          advance += run.glyphAdvances[index];
        }
      } else if (run.glyphIndices) {
        DWRITE_GLYPH_METRICS glyphs[64];
        for (UINT32 first = 0u; first < run.glyphCount; first += 64u) {
          const UINT32 count = min_of<UINT32>(64u, run.glyphCount - first);
          if (FAILED(run.fontFace->GetDesignGlyphMetrics(run.glyphIndices + first, count, glyphs, run.isSideways))) {
            return false;
          }
          for (UINT32 index = 0u; index < count; ++index) {
            advance += static_cast<float>(run.isSideways ? glyphs[index].advanceHeight : glyphs[index].advanceWidth) * scale;
          }
        }
      }
      float ascent = static_cast<float>(metrics.ascent) * scale, descent = static_cast<float>(metrics.descent) * scale;
      if (run.isSideways) {
        ascent = descent = (ascent + descent) * 0.5f;  // its glyphs lie across the baseline
      }
      const bool reversed = (run.bidiLevel & 1u) != 0u;
      const float start = reversed ? -advance : 0.0f, end = reversed ? 0.0f : advance;
      box = {baseline.x + start, baseline.y - ascent, baseline.x + end, baseline.y + descent};
      return box.right > box.left && box.bottom > box.top;
    }

    /**
     * What tells one draw from another: everything that decides what lands where. A text format
     * goes in by its properties, since an application may make a new one for every frame; a font
     * face can only go in as the object it is, which stays the same object for as long as a kept
     * draw holds it.
     */
    std::uint64_t sign(const draw_t &draw, const ID2D1RenderTarget *target) {
      std::uint64_t hash = 14695981039346656037ull;
      hash = mix_value(hash, draw.kind);
      hash = mix_value(hash, target);
      hash = mix_value(hash, draw.transform);
      hash = mix_value(hash, draw.dpi_x);
      hash = mix_value(hash, draw.dpi_y);
      hash = mix_value(hash, draw.antialias);
      hash = mix_value(hash, draw.colour);
      hash = mix_value(hash, draw.options);
      hash = mix_value(hash, draw.mode);
      hash = mix_value(hash, draw.rect);
      if (draw.kind == kind_e::text) {
        hash = mix(hash, draw.string, static_cast<std::size_t>(draw.length) * sizeof(WCHAR));
        WCHAR family[64] {};
        draw.format->GetFontFamilyName(family, 64u);
        hash = mix(hash, family, sizeof(family));
        hash = mix_value(hash, draw.format->GetFontSize());
        hash = mix_value(hash, draw.format->GetFontWeight());
        hash = mix_value(hash, draw.format->GetFontStyle());
        hash = mix_value(hash, draw.format->GetFontStretch());
        hash = mix_value(hash, draw.format->GetTextAlignment());
        hash = mix_value(hash, draw.format->GetParagraphAlignment());
        hash = mix_value(hash, draw.format->GetWordWrapping());
      } else if (draw.kind == kind_e::glyph_run) {
        const auto &run = draw.run;
        hash = mix_value(hash, draw.origin);
        hash = mix_value(hash, run.fontFace);
        hash = mix_value(hash, run.fontEmSize);
        hash = mix_value(hash, run.glyphCount);
        hash = mix_value(hash, run.isSideways);
        hash = mix_value(hash, run.bidiLevel);
        if (run.glyphIndices) {
          hash = mix(hash, run.glyphIndices, static_cast<std::size_t>(run.glyphCount) * sizeof(UINT16));
        }
        if (run.glyphAdvances) {
          hash = mix(hash, run.glyphAdvances, static_cast<std::size_t>(run.glyphCount) * sizeof(FLOAT));
        }
        if (run.glyphOffsets) {
          hash = mix(hash, run.glyphOffsets, static_cast<std::size_t>(run.glyphCount) * sizeof(DWRITE_GLYPH_OFFSET));
        }
      }
      return hash;
    }

    /** Turn what is drawn from `origin` on by quarter turns about it, as text down the page is. */
    void turn(D2D1_MATRIX_3X2_F &transform, const D2D1_POINT_2F origin, const unsigned quarters) {
      constexpr float cosines[4] {1.0f, 0.0f, -1.0f, 0.0f}, sines[4] {0.0f, 1.0f, 0.0f, -1.0f};
      const float c = cosines[quarters & 3u], s = sines[quarters & 3u];
      const float dx = origin.x - origin.x * c + origin.y * s, dy = origin.y - origin.x * s - origin.y * c;
      const D2D1_MATRIX_3X2_F page = transform;
      transform._11 = c * page._11 + s * page._21;
      transform._12 = c * page._12 + s * page._22;
      transform._21 = c * page._21 - s * page._11;
      transform._22 = c * page._22 - s * page._12;
      transform._31 = dx * page._11 + dy * page._21 + page._31;
      transform._32 = dx * page._12 + dy * page._22 + page._32;
    }

    /** Where a draw lands, in pixels of the picture. False where that cannot be told. */
    bool measure(draw_t &draw, box_t &box) {
      box_t local {};
      bool measured = false;
      if (draw.kind == kind_e::text) {
        // Direct2D lays this string out inside the rectangle; lay it out the same way.
        const auto &rect = draw.rect;
        const FLOAT width = max_of(rect.right - rect.left, 0.0f), height = max_of(rect.bottom - rect.top, 0.0f);
        const HRESULT made = draw.mode == DWRITE_MEASURING_MODE_NATURAL ?
                               own_dwrite->CreateTextLayout(draw.string, draw.length, draw.format, width, height, &draw.own_layout) :
                               own_dwrite->CreateGdiCompatibleTextLayout(draw.string, draw.length, draw.format, width, height, draw.dpi_y / 96.0f, reinterpret_cast<const DWRITE_MATRIX *>(&draw.transform), draw.mode == DWRITE_MEASURING_MODE_GDI_NATURAL, &draw.own_layout);
        DWRITE_TEXT_METRICS metrics {};
        if (SUCCEEDED(made) && draw.own_layout) {
          measured = SUCCEEDED(draw.own_layout->GetMetrics(&metrics)) && metrics.width > 0.0f && metrics.height > 0.0f;
          local = {rect.left + metrics.left, rect.top + metrics.top, rect.left + metrics.left + metrics.width, rect.top + metrics.top + metrics.height};
        }
      } else if (draw.kind == kind_e::line) {
        measured = true;
        local = {draw.rect.left, draw.rect.top, draw.rect.right, draw.rect.bottom};
      } else {
        measured = glyph_run_box(draw.origin, draw.run, local);
      }
      if (!measured) {
        return false;
      }
      box = {1e30f, 1e30f, -1e30f, -1e30f};
      const auto &transform = draw.transform;
      const float xs[4] {local.left, local.right, local.left, local.right}, ys[4] {local.top, local.top, local.bottom, local.bottom};
      for (int corner = 0; corner < 4; ++corner) {
        const float x = (xs[corner] * transform._11 + ys[corner] * transform._21 + transform._31) * draw.dpi_x / 96.0f;
        const float y = (xs[corner] * transform._12 + ys[corner] * transform._22 + transform._32) * draw.dpi_y / 96.0f;
        box = {min_of(box.left, x), min_of(box.top, y), max_of(box.right, x), max_of(box.bottom, y)};
      }
      return box.right > box.left && box.bottom > box.top && box.right - box.left < 16384.0f && box.bottom - box.top < 16384.0f;
    }

    /** Visible text was drawn on the picture: the application draws its text with Direct2D. */
    void note_draw(const std::uint64_t tick) {
      last_draw_tick = tick;
      if (!drawing) {
        drawing = true;
        gdi::forget();
        d3d11::forget();
        // Another part may have published since. The picture is published again when this
        // drawing ends, also where all of its text is only compared.
        batch_open = true;
        batch_tick = tick;
      }
    }

    /** The picture is about to change: open the batch and the helper's own drawing. */
    void open_batch(const std::uint64_t tick) {
      if (!batch_open) {
        batch_open = true;
        batch_tick = tick;
      }
      if (!own_drawing) {
        own_target->BeginDraw();
        own_drawing = true;
      }
    }

    /**
     * Repeat a draw on the helper's picture, which is mid-draw, in the application's colour, so
     * the picture shows the text as the application's own surface does: an outline pass dark,
     * the fill over it light.
     */
    void issue(const draw_t &draw) {
      own_target->SetDpi(draw.dpi_x, draw.dpi_y);
      own_target->SetTransform(&draw.transform);
      // ClearType writes no alpha, and the host reads nothing else.
      own_target->SetTextAntialiasMode(draw.antialias == D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE ? D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE : draw.antialias);
      own_brush->SetColor(draw.colour);
      if (draw.kind == kind_e::text && draw.own_layout) {
        own_target->DrawTextLayout(D2D1::Point2F(draw.rect.left, draw.rect.top), draw.own_layout, own_brush, draw.options);
      } else if (draw.kind == kind_e::glyph_run) {
        own_target->DrawGlyphRun(draw.origin, &draw.run, own_brush, draw.mode);
      } else if (draw.kind == kind_e::line) {
        own_target->FillRectangle(draw.rect, own_brush);
      }
      ++batch_draws;
    }

    /**
     * The comparison is over. Where the application drew every kept draw again, the picture
     * stands as it is. Where it stopped short, or drew something else, the picture is redone as
     * the draws that were drawn again, from their kept copies.
     */
    void settle_match(const std::uint64_t tick) {
      matching = false;
      if (match_index >= frame_count) {
        ++frames_repeated;
        // The application has just drawn all of this again: its text is of now, not text that
        // a draw laid over it would replace.
        for (std::uint32_t index = 0u; index < box_count; ++index) {
          boxes[index].first_tick = tick;
          boxes[index].batch = batch;
        }
        return;
      }
      ++frames_redone;
      truncate_frame(match_index);
      enter_call();
      open_batch(tick);
      own_target->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
      box_count = 0u;
      batch_draws = 0u;
      for (unsigned index = 0u; index < frame_count; ++index) {
        if (frame[index].have_box) {
          record(frame[index].box, tick);
        }
        issue(frame[index]);
      }
      leave_call();
    }

    /**
     * The colour a brush gives to text. False where nothing of the text is seen. The brush's
     * alpha is left out of the colour: whether faint text is on screen is the host's finding,
     * from the picture.
     */
    bool colour_of(ID2D1Brush *brush, D2D1_COLOR_F &colour) {
      colour = {1.0f, 1.0f, 1.0f, 1.0f};
      float alpha = brush ? brush->GetOpacity() : 1.0f;
      ID2D1SolidColorBrush *solid = nullptr;
      if (brush && SUCCEEDED(brush->QueryInterface(__uuidof(ID2D1SolidColorBrush), reinterpret_cast<void **>(&solid))) && solid) {
        colour = solid->GetColor();
        alpha *= colour.a;
        colour.a = 1.0f;
        solid->Release();
      }
      return alpha >= least_visible_alpha;
    }

    /**
     * Common path of the three hooks, for visible text. A draw that repeats the kept one in its
     * place is only counted. Any other is repeated on the helper's render target, where it lands
     * is noted, and it is kept for the frames to come.
     *
     * Everything the application's own objects have to say is asked without the lock. Those of a
     * multi-threaded factory wait for the factory's lock, and another thread may hold that one
     * while it presents its swap chain, as Direct2D asks it to, and wait for the helper's there.
     */
    void observe(ID2D1RenderTarget *target, draw_t &draw, const unsigned quarter_turns = 0u) {
      target->GetTransform(&draw.transform);
      if (quarter_turns != 0u) {
        turn(draw.transform, draw.origin, quarter_turns);
      }
      target->GetDpi(&draw.dpi_x, &draw.dpi_y);
      draw.antialias = target->GetTextAntialiasMode();
      draw.signature = sign(draw, target);
      const D2D1_SIZE_U size = target->GetPixelSize();

      EnterCriticalSection(&state_lock);
      std::uint64_t tick = GetTickCount64();
      ++draws_seen;
      const bool repeats = matching && target == text_target && match_index < frame_count && frame[match_index].signature == draw.signature;
      if (repeats) {
        ++match_index;
        ++draws_compared;
        match_ended = false;
        note_draw(tick);
      }
      // Text on a target that is not the picture's is no part of the frame, nor its end.
      const bool wanted = !repeats && takes(size);
      LeaveCriticalSection(&state_lock);
      if (!wanted) {
        return;
      }
      const void *const bitmap = bitmap_of(target);
      draw.have_box = measure(draw, draw.box);

      EnterCriticalSection(&state_lock);
      tick = GetTickCount64();
      if (matching) {
        settle_match(tick);
      }
      bool kept = false;
      if (bind(size)) {
        note_draw(tick);
        text_target = target;
        text_bitmap = bitmap;
        enter_call();
        open_batch(tick);
        if (draw.have_box) {
          if (replaces_older(draw.box, tick)) {
            retire_older();
          }
          record(draw.box, tick);
        }
        issue(draw);
        leave_call();
        kept = keep(draw);
        // The first draws show how the application draws its text; the log is for more than them.
        static unsigned logged_draws = 0u;
        if (draw.have_box && logged_draws < 600u) {
          ++logged_draws;
          log_line("text %.1f,%.1f-%.1f,%.1f batch %u kind %u", draw.box.left, draw.box.top, draw.box.right, draw.box.bottom, batch, static_cast<unsigned>(draw.kind));
        }
        // The application's EndDraw publishes. An application that keeps one drawing open for long
        // is still published in steps.
        if (tick - batch_tick >= longest_batch_ms) {
          flush_batch();
        }
      }
      LeaveCriticalSection(&state_lock);
      if (!kept && draw.own_layout) {
        draw.own_layout->Release();
      }
    }

    /**
     * Reads a layout of the application's by having it drawn: each glyph run and line of it is
     * observed as a draw of its own, in the colour of its own brush, where Direct2D puts it. The
     * layout cannot be drawn on the helper's render target: a brush set into it belongs to the
     * application's factory, and an object set into it, a small image for one, is drawn by the
     * application's own code. Such an object is left out. Lives for the length of one call.
     */
    class layout_reader_t final: public IDWriteTextRenderer1 {
    public:
      layout_reader_t(ID2D1RenderTarget *target, ID2D1Brush *brush, const D2D1_DRAW_TEXT_OPTIONS options):
          target_(target),
          brush_(brush),
          options_(options) {
      }

      HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **object) override {
        const bool known = IsEqualGUID(id, __uuidof(IDWriteTextRenderer1)) || IsEqualGUID(id, __uuidof(IDWriteTextRenderer)) || IsEqualGUID(id, __uuidof(IDWritePixelSnapping)) || IsEqualGUID(id, __uuidof(IUnknown));
        *object = known ? this : nullptr;
        return known ? S_OK : E_NOINTERFACE;
      }

      ULONG STDMETHODCALLTYPE AddRef() override {
        return 1u;
      }

      ULONG STDMETHODCALLTYPE Release() override {
        return 1u;
      }

      HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void *, WINBOOL *disabled) override {
        *disabled = (options_ & D2D1_DRAW_TEXT_OPTIONS_NO_SNAP) != 0;
        return S_OK;
      }

      HRESULT STDMETHODCALLTYPE GetCurrentTransform(void *, DWRITE_MATRIX *transform) override {
        target_->GetTransform(reinterpret_cast<D2D1_MATRIX_3X2_F *>(transform));
        return S_OK;
      }

      HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void *, FLOAT *pixels) override {
        FLOAT x = 96.0f, y = 96.0f;
        target_->GetDpi(&x, &y);
        *pixels = y / 96.0f;
        return S_OK;
      }

      HRESULT STDMETHODCALLTYPE DrawGlyphRun(void *, FLOAT x, FLOAT y, DWRITE_GLYPH_ORIENTATION_ANGLE angle, DWRITE_MEASURING_MODE mode, const DWRITE_GLYPH_RUN *run, const DWRITE_GLYPH_RUN_DESCRIPTION *, IUnknown *effect) override {
        draw_t draw = begin(kind_e::glyph_run, x, y);
        draw.mode = mode;
        if (run->glyphCount == 0u || !run->glyphIndices || !colour_of(effect, draw.colour)) {
          return S_OK;
        }
        draw.run = *run;
        // The glyphs of a sideways run lie on their side until they are turned once more.
        observe(target_, draw, angle + (run->isSideways ? 1u : 0u));
        return S_OK;
      }

      HRESULT STDMETHODCALLTYPE DrawGlyphRun(void *context, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE mode, const DWRITE_GLYPH_RUN *run, const DWRITE_GLYPH_RUN_DESCRIPTION *description, IUnknown *effect) override {
        return DrawGlyphRun(context, x, y, DWRITE_GLYPH_ORIENTATION_ANGLE_0_DEGREES, mode, run, description, effect);
      }

      HRESULT STDMETHODCALLTYPE DrawUnderline(void *, FLOAT x, FLOAT y, DWRITE_GLYPH_ORIENTATION_ANGLE angle, const DWRITE_UNDERLINE *line, IUnknown *effect) override {
        return draw_line(x, y, angle, line->width, line->offset, line->thickness, effect);
      }

      HRESULT STDMETHODCALLTYPE DrawUnderline(void *, FLOAT x, FLOAT y, const DWRITE_UNDERLINE *line, IUnknown *effect) override {
        return draw_line(x, y, DWRITE_GLYPH_ORIENTATION_ANGLE_0_DEGREES, line->width, line->offset, line->thickness, effect);
      }

      HRESULT STDMETHODCALLTYPE DrawStrikethrough(void *, FLOAT x, FLOAT y, DWRITE_GLYPH_ORIENTATION_ANGLE angle, const DWRITE_STRIKETHROUGH *line, IUnknown *effect) override {
        return draw_line(x, y, angle, line->width, line->offset, line->thickness, effect);
      }

      HRESULT STDMETHODCALLTYPE DrawStrikethrough(void *, FLOAT x, FLOAT y, const DWRITE_STRIKETHROUGH *line, IUnknown *effect) override {
        return draw_line(x, y, DWRITE_GLYPH_ORIENTATION_ANGLE_0_DEGREES, line->width, line->offset, line->thickness, effect);
      }

      HRESULT STDMETHODCALLTYPE DrawInlineObject(void *, FLOAT, FLOAT, DWRITE_GLYPH_ORIENTATION_ANGLE, IDWriteInlineObject *, WINBOOL, WINBOOL, IUnknown *) override {
        return S_OK;
      }

      HRESULT STDMETHODCALLTYPE DrawInlineObject(void *, FLOAT, FLOAT, IDWriteInlineObject *, WINBOOL, WINBOOL, IUnknown *) override {
        return S_OK;
      }

    private:
      draw_t begin(const kind_e kind, const FLOAT x, const FLOAT y) const {
        draw_t draw {};
        draw.kind = kind;
        draw.origin = {x, y};
        return draw;
      }

      /** The colour of a part of the text: its own brush's, or that of the whole draw. */
      bool colour_of(IUnknown *effect, D2D1_COLOR_F &colour) const {
        ID2D1Brush *own = nullptr;
        if (effect) {
          effect->QueryInterface(__uuidof(ID2D1Brush), reinterpret_cast<void **>(&own));
        }
        const bool visible = d2d::colour_of(own ? own : brush_, colour);
        if (own) {
          own->Release();
        }
        return visible;
      }

      HRESULT draw_line(const FLOAT x, const FLOAT y, const DWRITE_GLYPH_ORIENTATION_ANGLE angle, const FLOAT width, const FLOAT offset, const FLOAT thickness, IUnknown *effect) const {
        draw_t draw = begin(kind_e::line, x, y);
        draw.rect = {x, y + offset, x + width, y + offset + thickness};
        if (colour_of(effect, draw.colour)) {
          observe(target_, draw, angle);
        }
        return S_OK;
      }

      ID2D1RenderTarget *target_;
      ID2D1Brush *brush_;
      D2D1_DRAW_TEXT_OPTIONS options_;
    };

    void STDMETHODCALLTYPE draw_text_hook(ID2D1RenderTarget *self, const WCHAR *string, UINT32 length, IDWriteTextFormat *format, const D2D1_RECT_F *rect, ID2D1Brush *brush, D2D1_DRAW_TEXT_OPTIONS options, DWRITE_MEASURING_MODE mode) {
      if (!nested() && string && length != 0u && length <= 65536u && format && rect && own_dwrite) {
        draw_t draw {};
        draw.kind = kind_e::text;
        draw.string = string;
        draw.length = length;
        draw.format = format;
        draw.rect = *rect;
        draw.options = options;
        draw.mode = mode;
        if (colour_of(brush, draw.colour)) {
          observe(self, draw);
        }
      }
      enter_call();
      original_draw_text(self, string, length, format, rect, brush, options, mode);
      leave_call();
    }

    void STDMETHODCALLTYPE draw_text_layout_hook(ID2D1RenderTarget *self, D2D1_POINT_2F origin, IDWriteTextLayout *layout, ID2D1Brush *brush, D2D1_DRAW_TEXT_OPTIONS options) {
      if (!nested() && layout) {
        layout_reader_t reader(self, brush, options);
        layout->Draw(nullptr, &reader, origin.x, origin.y);
      }
      enter_call();
      original_draw_text_layout(self, origin, layout, brush, options);
      leave_call();
    }

    void STDMETHODCALLTYPE draw_glyph_run_hook(ID2D1RenderTarget *self, D2D1_POINT_2F baseline, const DWRITE_GLYPH_RUN *run, ID2D1Brush *brush, DWRITE_MEASURING_MODE mode) {
      if (!nested() && run && run->glyphCount != 0u && run->glyphCount <= 65536u && run->glyphIndices) {
        draw_t draw {};
        draw.kind = kind_e::glyph_run;
        draw.run = *run;
        draw.origin = baseline;
        draw.mode = mode;
        if (colour_of(brush, draw.colour)) {
          observe(self, draw);
        }
      }
      enter_call();
      original_draw_glyph_run(self, baseline, run, brush, mode);
      leave_call();
    }

    void STDMETHODCALLTYPE clear_hook(ID2D1RenderTarget *self, const D2D1_COLOR_F *colour) {
      const patched_vtable_t *originals = originals_of(self);
      if (!nested() && self == text_target) {
        const void *const bitmap = bitmap_of(self);
        const D2D1_SIZE_U size = self->GetPixelSize();
        EnterCriticalSection(&state_lock);
        // The application wiped the surface its text is on: that text is gone, whatever it draws
        // next. This is the only erasure Direct2D names; text painted over is not noticed here.
        if (self == text_target && own_target && bitmap == text_bitmap) {
          const std::uint64_t tick = GetTickCount64();
          // Wiped again with nothing drawn since the last wipe: still the same wipe, also where
          // the application ended a drawing in between, unless that was long enough ago for the
          // text to be gone.
          const bool same_wipe = matching && match_index == 0u && !(match_ended && tick - match_ended_tick >= longest_batch_ms);
          if (matching && !same_wipe) {
            settle_match(tick);  // the frame before ended short of its text
          }
          if (same_wipe) {
            // The comparison goes on from where it stands.
          } else if (frame_exact && frame_count != 0u && fits(size)) {
            // Most likely the same text follows: compare before wiping anything.
            matching = true;
            match_index = 0u;
            match_ended = false;
          } else if (!frame_exact || frame_count != 0u || box_count != 0u) {
            enter_call();
            open_batch(tick);
            own_target->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
            leave_call();
            box_count = 0u;
            batch_draws = 0u;
            truncate_frame(0u);
            frame_exact = true;
          }
        }
        LeaveCriticalSection(&state_lock);
      }
      if (originals) {
        originals->clear(self, colour);
      }
    }

    HRESULT STDMETHODCALLTYPE end_draw_hook(ID2D1RenderTarget *self, D2D1_TAG *tag1, D2D1_TAG *tag2) {
      const patched_vtable_t *originals = originals_of(self);
      if (!nested() && self == text_target) {
        EnterCriticalSection(&state_lock);
        // The application finished the drawing its text was part of: publish that text as one.
        if (self == text_target) {
          if (matching && match_index < frame_count && !match_ended) {
            // It may go on drawing the rest in another step; the idle check tells if it does not.
            match_ended = true;
            match_ended_tick = GetTickCount64();
          }
          flush_batch();
        }
        LeaveCriticalSection(&state_lock);
      }
      return originals ? originals->end_draw(self, tag1, tag2) : E_FAIL;
    }

    /**
     * Every Direct2D render target class has its own vtable, but they share the text-drawing
     * implementations. Find each vtable inside d2d1.dll whose text slots hold those shared
     * functions and point them at the hooks.
     */
    unsigned patch_render_target_vtables(const HMODULE module, ID2D1RenderTarget *sample) {
      void **sample_vtable = *reinterpret_cast<void ***>(sample);
      void *const text = sample_vtable[slot_draw_text];
      void *const text_layout = sample_vtable[slot_draw_text_layout];
      void *const glyph_run = sample_vtable[slot_draw_glyph_run];
      original_draw_text = reinterpret_cast<draw_text_fn>(text);
      original_draw_text_layout = reinterpret_cast<draw_text_layout_fn>(text_layout);
      original_draw_glyph_run = reinterpret_cast<draw_glyph_run_fn>(glyph_run);

      const auto *base = reinterpret_cast<const std::uint8_t *>(module);
      const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
      const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
      const IMAGE_SECTION_HEADER *sections = IMAGE_FIRST_SECTION(nt);
      unsigned patched = 0u;
      for (unsigned index = 0u; index < nt->FileHeader.NumberOfSections; ++index) {
        const auto &header = sections[index];
        // The vtables may live in a read-only data section or merged into the code section.
        if ((header.Characteristics & IMAGE_SCN_MEM_READ) == 0u) {
          continue;
        }
        auto **begin = reinterpret_cast<void **>(const_cast<std::uint8_t *>(base) + header.VirtualAddress);
        const std::size_t count = header.Misc.VirtualSize / sizeof(void *);
        for (std::size_t word = 0u; word + 2u < count; ++word) {
          // DrawText and DrawTextLayout are adjacent and shared by every class. Some classes have
          // their own DrawGlyphRun; that slot is hooked only where it is the known shared one.
          if (begin[word] != text || begin[word + 1u] != text_layout) {
            continue;
          }
          const bool shared_glyph_run = begin[word + 2u] == glyph_run;
          // The whole vtable, from its first slot to EndDraw, must lie inside this section.
          if (word < slot_draw_text || word - slot_draw_text + slot_end_draw >= count || patched_vtable_count == max_patched_vtables) {
            continue;
          }
          void **vtable = &begin[word - slot_draw_text];
          DWORD old_protection = 0u;
          if (!VirtualProtect(vtable, (slot_end_draw + 1u) * sizeof(void *), PAGE_EXECUTE_READWRITE, &old_protection)) {
            continue;
          }
          // A hook may run as soon as its slot is written, and looks its original up here.
          patched_vtables[patched_vtable_count] = {vtable, reinterpret_cast<clear_fn>(vtable[slot_clear]), reinterpret_cast<end_draw_fn>(vtable[slot_end_draw])};
          InterlockedIncrement(reinterpret_cast<volatile LONG *>(&patched_vtable_count));
          // EndDraw first: once a text slot is patched, its batch needs the hook that ends it.
          vtable[slot_end_draw] = reinterpret_cast<void *>(&end_draw_hook);
          vtable[slot_clear] = reinterpret_cast<void *>(&clear_hook);
          vtable[slot_draw_text] = reinterpret_cast<void *>(&draw_text_hook);
          vtable[slot_draw_text_layout] = reinterpret_cast<void *>(&draw_text_layout_hook);
          if (shared_glyph_run) {
            vtable[slot_draw_glyph_run] = reinterpret_cast<void *>(&draw_glyph_run_hook);
          }
          VirtualProtect(vtable, (slot_end_draw + 1u) * sizeof(void *), old_protection, &old_protection);
          ++patched;
        }
      }
      return patched;
    }
  }  // namespace

  bool install() {
    if (install_settled) {
      return true;
    }
    // The helper brings neither library into an application that does not use them.
    const HMODULE direct2d = GetModuleHandleW(L"d2d1.dll");
    const HMODULE directwrite = GetModuleHandleW(L"dwrite.dll");
    if (!direct2d || !directwrite) {
      return false;
    }
    install_settled = true;
    using create_d2d_fn = HRESULT(WINAPI *)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS *, void **);
    using create_dwrite_fn = HRESULT(WINAPI *)(DWRITE_FACTORY_TYPE, REFIID, IUnknown **);
    const auto create_d2d = reinterpret_cast<create_d2d_fn>(reinterpret_cast<void *>(GetProcAddress(direct2d, "D2D1CreateFactory")));
    const auto create_dwrite = reinterpret_cast<create_dwrite_fn>(reinterpret_cast<void *>(GetProcAddress(directwrite, "DWriteCreateFactory")));
    if (!create_d2d || !create_dwrite ||
        FAILED(create_d2d(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void **>(&own_factory))) || !own_factory ||
        FAILED(create_dwrite(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(&own_dwrite))) || !own_dwrite) {
      log_line("Direct2D or DirectWrite unavailable");
      return true;
    }
    const auto properties = own_properties();
    ID2D1DCRenderTarget *sample = nullptr;
    if (FAILED(own_factory->CreateDCRenderTarget(&properties, &sample)) || !sample) {
      log_line("sample render target unavailable");
      return true;
    }
    const unsigned patched = patch_render_target_vtables(direct2d, sample);
    sample->Release();
    log_line("patched %u render target vtables", patched);
    return true;
  }

  bool active() {
    return drawing;
  }

  void idle(const std::uint64_t tick) {
    if (drawing && tick - last_draw_tick >= rebind_after_ms) {
      drawing = false;
    }
    // The application wiped its surface, ended its drawing and has not drawn all its text
    // again since: the rest is gone. An application that draws in several steps continues at
    // once, and a slow frame has not ended its drawing, so neither is cut short here.
    if (matching && match_ended && tick - match_ended_tick >= longest_batch_ms) {
      settle_match(tick);
      flush_batch();
    }
    // A clear may precede the same text in a slow frame. Only EndDraw can publish a clear
    // on its own. The idle timeout still bounds publication of glyphs drawn in long batches.
    if (batch_open && batch_draws != 0u && tick - last_draw_tick >= longest_batch_ms) {
      flush_batch();
    }
    counted_tick = counted_tick ? counted_tick : tick;
    if (tick - counted_tick >= 5000u) {
      if (draws_seen != 0u) {
        log_line("5 s: %u text draws, %u only compared; %u frames repeated, %u redone", draws_seen, draws_compared, frames_repeated, frames_redone);
      }
      draws_seen = draws_compared = frames_repeated = frames_redone = 0u;
      counted_tick = tick;
    }
  }
}  // namespace sunshine_text_hook::helper::d2d
