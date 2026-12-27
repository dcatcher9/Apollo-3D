// SPDX-License-Identifier: GPL-3.0-only
/**
 * @file tools/text_hook/text_hook_core.h
 * @brief What the parts of the in-application text helper share: the lock, the published
 * picture and its publication.
 *
 * The helper is linked into another application without a C++ runtime library: plain arrays,
 * no exceptions, no allocation through `new`.
 */
#pragma once

#include "text_hook_shared.h"

#include <windows.h>

namespace sunshine_text_hook::helper {
  /// Text drawn in many calls is published as one piece: when the drawing it belongs to ends, or
  /// after this long, whichever comes first.
  inline constexpr std::uint64_t longest_batch_ms = 50u;

  template<class T>
  constexpr T min_of(const T a, const T b) {
    return a < b ? a : b;
  }

  template<class T>
  constexpr T max_of(const T a, const T b) {
    return a > b ? a : b;
  }

  /// Guards everything below and the state of all three parts. Recursive. Whoever holds it calls
  /// nothing that may wait for a lock of the application's or of the module loader: another
  /// thread may hold that one and wait for this in a hook.
  extern CRITICAL_SECTION state_lock;

  /** One line into the diagnostic log, which exists only where its owner asked for it. */
  void log_line(const char *format, ...);
  /** True where there is such a log, for work that is done only to fill it. */
  bool logging();

  /**
   * Per thread: true inside an application's text call the helper is forwarding, and inside the
   * helper's own drawing. A hooked function reached from there is the same text once more, or
   * the helper's own, so only a call that is not nested is observed.
   */
  bool nested();
  void enter_call();
  void leave_call();

  /**
   * A picture of text: premultiplied BGRA, top row first. Each part draws on one of its own and
   * publishes from it, so the host never sees one half drawn.
   */
  struct surface_t {
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
    const std::uint32_t *pixels = nullptr;  ///< Null while there is no picture.
  };

  /**
   * Publish the rows [top, bottom) of a part's picture, and the rows of it that hold text. The
   * host is told nothing when nothing differs from what it has.
   *
   * The published picture is the part's whose text was drawn last. A part without text leaves
   * it to another one whose text is in it, and one that takes it over publishes its own whole.
   */
  void publish(const surface_t &picture, std::uint32_t top, std::uint32_t bottom, source_e source, std::uint32_t text_top, std::uint32_t text_bottom, HWND window);

  namespace d2d {
    /// Patch the Direct2D render-target vtables. False while the application has not loaded
    /// Direct2D and DirectWrite; worth calling again later.
    bool install();
    /// True while the application draws text with Direct2D, and for a moment after it. The other
    /// parts rest meanwhile. Read without the lock, and again under it by whoever then acts on it.
    bool active();
    /// Publish a batch that has seen no text draw for a while, and tell when there is no text.
    void idle(std::uint64_t tick);
  }  // namespace d2d

  namespace d3d11 {
    /// Patch the Direct3D 11 vtables. False while the application has not loaded Direct3D 11;
    /// worth calling again later.
    bool install();
    /// The application took a glyph's bitmap or outline from GDI: text is being composed.
    void glyphs_taken();
    /// Direct2D text has appeared: forget what goes stale while this part rests.
    void forget();
  }  // namespace d3d11

  namespace gdi {
    /// Point the GDI imports of the application's modules at the hooks. Modules loaded since the
    /// last call are covered by calling it again.
    void install();
    /// Publish changes to the window's text that no present-like call has published.
    void idle(std::uint64_t tick);
    /// Direct2D text has appeared: forget everything followed so far.
    void forget();
  }  // namespace gdi
}  // namespace sunshine_text_hook::helper
