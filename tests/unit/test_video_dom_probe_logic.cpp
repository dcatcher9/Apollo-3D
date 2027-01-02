/**
 * @file tests/unit/test_video_dom_probe_logic.cpp
 * @brief Tests for Chromium video DOM probe parsing, selection, and machine-mode policy.
 */

#include "tools/video_dom_probe/probe_logic.h"
#include "tools/video_dom_probe/extension_protocol.h"

#include <array>
#include <gtest/gtest.h>
#include <memory>
#ifdef _WIN32
  #include "tools/video_dom_probe/extension_receiver.h"
#endif

namespace {
  namespace probe = video_dom_probe;
  namespace ext = video_dom_probe::extension;

  constexpr probe::rect_t browser {0, 0, 1920, 1080};

  [[nodiscard]] probe::video_candidate_t candidate(
    long id,
    probe::rect_t rect,
    bool available = true,
    bool contained = true
  ) {
    return {
      .unique_id = id,
      .element_rect = rect,
      .visible_rect = rect,
      .available = available,
      .fully_contained = contained,
      .credible_size = true,
      .fullscreen_available = available,
    };
  }
}  // namespace

TEST(VideoDomProbeLogic, OnlySettledNestedDocumentsWithExplicitEmptyBoundsCanBeExcluded) {
  EXPECT_TRUE(probe::empty_subdocument(true, false, true, 0, 49));
  EXPECT_TRUE(probe::empty_subdocument(true, false, true, 160, 0));
  EXPECT_TRUE(probe::empty_subdocument(true, false, true, 0, 0));
  EXPECT_FALSE(probe::empty_subdocument(false, false, true, 0, 0));
  EXPECT_FALSE(probe::empty_subdocument(true, true, true, 0, 0));
  EXPECT_FALSE(probe::empty_subdocument(true, false, false, 0, 49));
  EXPECT_FALSE(probe::empty_subdocument(true, false, true, -1, 0));
  EXPECT_FALSE(probe::empty_subdocument(true, false, true, 0, -1));
  EXPECT_FALSE(probe::empty_subdocument(true, false, true, 1, 1));
}

TEST(VideoDomProbeLogic, ParsesOnlyAnExactUnescapedVideoTag) {
  const auto ordinary = probe::match_video_tag(L"display:block;tag:video;class:player;");
  EXPECT_TRUE(ordinary.valid);
  EXPECT_TRUE(ordinary.is_video);

  const auto folded = probe::match_video_tag(L"TAG:VIDEO;");
  EXPECT_TRUE(folded.valid);
  EXPECT_TRUE(folded.is_video);

  const auto false_value = probe::match_video_tag(L"tag:videography;");
  EXPECT_TRUE(false_value.valid);
  EXPECT_FALSE(false_value.is_video);

  const auto embedded = probe::match_video_tag(L"description:tag\\:video;tag:div;");
  EXPECT_TRUE(embedded.valid);
  EXPECT_FALSE(embedded.is_video);
}

TEST(VideoDomProbeLogic, RejectsMalformedOrConflictingAttributes) {
  EXPECT_FALSE(probe::match_video_tag(L"").valid);
  EXPECT_FALSE(probe::match_video_tag(L"tag").valid);
  EXPECT_FALSE(probe::match_video_tag(L"tag:video\\").valid);
  EXPECT_FALSE(probe::match_video_tag(L"t\\ag:video;").valid);
  EXPECT_FALSE(probe::match_video_tag(L"tag:v\\ideo;").valid);
  EXPECT_FALSE(probe::match_video_tag(L"tag:video;tag:div;").valid);
  EXPECT_FALSE(probe::match_video_tag(std::wstring_view(L"tag:video\0tag:div", 17)).valid);
}

#ifdef _WIN32
TEST(VideoDomExtension, WindowsReceiverDropsExpiredRevokedAndDisconnectedReports) {
  // Keep the real WM_COPYDATA and PID checks, but control the focus signal
  // without activating a window or depending on the desktop's current focus.
  static thread_local HWND focused;
  ext::receiver_t receiver([] { return focused; });
  ASSERT_TRUE(receiver.start([](const ext::packet_t &p) {
    const probe::rect_t viewport {0, 0, p.width, p.height};
    return ext::select(p, viewport, viewport, false).has_value();
  }));
  HWND target = nullptr;
  DWORD pid {};
  do {
    target = FindWindowExW(HWND_MESSAGE, target, ext::receiver_class, nullptr);
    ASSERT_NE(target, nullptr);
    GetWindowThreadProcessId(target, &pid);
  } while (pid != GetCurrentProcessId());

  auto packet = ext::decode("[1,1000,45,1920,1080,21,0,0,400,300]", 1000);
  ASSERT_TRUE(packet);
  packet->bridge = pid;
  struct test_root_t {
    HWND window = CreateWindowExW(0, L"Static", L"", WS_POPUP, 0, 0, 640, 480, nullptr, nullptr, nullptr, nullptr);
    ~test_root_t() { if (window) DestroyWindow(window); }
  } root;
  ASSERT_NE(nullptr, root.window);
  focused = root.window;
  packet->pid = pid;
  packet->window = reinterpret_cast<std::uintptr_t>(root.window);
  COPYDATASTRUCT data {ext::message_id, sizeof(*packet), &*packet};
  const auto send = [&]() {
    packet->sent_ms = GetTickCount64();
    return SendMessageW(target, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data));
  };
  ASSERT_TRUE(send());
  EXPECT_TRUE(receiver.fresh());
  receiver.packet.pictures[0] = {10, 10, 300, 200};
  data.cbData = offsetof(ext::packet_t, pictures) - 1;
  EXPECT_FALSE(send());
  data.cbData = offsetof(ext::packet_t, pictures);
  ASSERT_TRUE(send());
  EXPECT_EQ(receiver.packet.pictures[0], probe::rect_t {});
  data.cbData = sizeof(*packet);
  test_root_t other;
  ASSERT_NE(other.window, nullptr);
  const auto previous = *packet;
  focused = other.window;
  // A different browser moves on top. Revoke pixels immediately, but
  // a blank or unusable challenger has not replaced the old document.
  receiver.dirty = false;
  receiver.covered(root.window);
  EXPECT_TRUE(receiver.dirty);
  EXPECT_FALSE(receiver.fresh());
  EXPECT_EQ(receiver.loss_reason(), "covered");
  EXPECT_EQ(receiver.packet.sent_ms, previous.sent_ms);
  receiver.dirty = false;
  packet->window = reinterpret_cast<std::uintptr_t>(other.window);
  packet->document = 46;
  packet->elements[0].rect = packet->elements[0].visible = {30, 40, 150, 108};
  EXPECT_FALSE(send());
  packet->elements[0].rect = {20, 1064, 660, 1424};
  packet->elements[0].visible = {20, 1064, 660, 1080};
  EXPECT_FALSE(send());
  EXPECT_FALSE(receiver.dirty);
  EXPECT_EQ(receiver.packet.document, previous.document);
  const auto challenger = *packet;
  *packet = previous;
  data.dwData = ext::continuation_message_id;
  ++packet->document;
  EXPECT_FALSE(send());
  --packet->document;
  receiver.invalidate_document(other.window);
  EXPECT_FALSE(receiver.fresh());
  packet->elements[0].rect = packet->elements[0].visible = {30, 40, 900, 540};
  ASSERT_TRUE(send());
  EXPECT_TRUE(receiver.fresh());
  EXPECT_EQ(receiver.packet.elements[0].visible, packet->elements[0].visible);
  // While B still covers A, even repeated valid heartbeats from A must
  // leave B's IA2 traversal running. Moving B aside restores A without focus.
  bool uncovered = false;
  const auto visible = [&](HWND window, probe::rect_t rect) {
    EXPECT_EQ(window, root.window);
    EXPECT_EQ(rect, packet->elements[0].visible);
    return uncovered;
  };
  const auto browser = [&](HWND window) { return window == other.window; };
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(send());
    EXPECT_FALSE(receiver.can_publish(packet->elements[0].visible, visible, browser));
    EXPECT_TRUE(receiver.fresh());
  }
  uncovered = true;
  ASSERT_TRUE(send());
  EXPECT_TRUE(receiver.can_publish(packet->elements[0].visible, visible, browser));
  EXPECT_FALSE(receiver.can_publish({}, visible, browser));
  data.dwData = ext::message_id;
  *packet = challenger;
  packet->elements[0].rect = packet->elements[0].visible = {0, 0, 1280, 720};
  packet->elements[0].cause = 1;
  packet->elements[0].media_id = 62;
  packet->pictures[0] = ext::empty_picture;
  EXPECT_FALSE(send());
  EXPECT_EQ(receiver.packet.document, previous.document);
  packet->pictures[0] = {};
  ASSERT_TRUE(send());
  EXPECT_EQ(receiver.packet.document, challenger.document);
  packet->document = previous.document;
  packet->count = 0;
  packet->release_reason = 4;
  EXPECT_FALSE(send());
  EXPECT_TRUE(receiver.fresh());
  *packet = previous;
  packet->elements[0].rect = packet->elements[0].visible = {0, 0, 1280, 720};
  focused = root.window;
  ASSERT_TRUE(send());
  focused = nullptr;
  ASSERT_TRUE(send());
  EXPECT_TRUE(receiver.fresh());
  packet->count = 0;
  packet->release_reason = ext::no_visible_player;
  ASSERT_TRUE(send());
  EXPECT_FALSE(receiver.fresh());
  receiver.covered(root.window);
  const auto suspension_started = receiver.packet.sent_ms;
  *packet = challenger;
  focused = other.window;
  EXPECT_FALSE(send());
  EXPECT_EQ(receiver.packet.sent_ms, suspension_started);
  *packet = previous;
  focused = nullptr;
  packet->count = 1;
  packet->release_reason = 0;
  data.dwData = ext::continuation_message_id;
  ASSERT_TRUE(send());
  EXPECT_TRUE(receiver.fresh());
  data.dwData = ext::message_id;
  ++packet->pid;
  EXPECT_FALSE(send());
  --packet->pid;
  ++receiver.packet.pid;
  EXPECT_FALSE(receiver.fresh());
  --receiver.packet.pid;
  receiver.covered(root.window);
  receiver.invalidate_document(root.window);
  receiver.covered(root.window);
  EXPECT_EQ(receiver.loss_reason(), "page-event");
  EXPECT_FALSE(receiver.fresh());
  EXPECT_FALSE(send());
  focused = root.window;
  ASSERT_TRUE(send());
  receiver.covered(root.window);
  receiver.packet.sent_ms -= ext::lifetime_ms + 1;
  EXPECT_FALSE(receiver.fresh());
  data.dwData = ext::continuation_message_id;
  EXPECT_FALSE(send());
  data.dwData = ext::message_id;
  ASSERT_TRUE(send());
  packet->count = 0;
  ++packet->bridge;
  EXPECT_FALSE(send());
  EXPECT_TRUE(receiver.fresh());
  --packet->bridge;
  packet->release_reason = 7;
  EXPECT_TRUE(send());
  EXPECT_FALSE(receiver.fresh());
  EXPECT_EQ(receiver.loss_reason(), "clipping");
}
#endif

TEST(VideoDomExtension, ScopedWithdrawalOnlyReleasesTheMatchingDocument) {
  std::int64_t reported {};
  ASSERT_TRUE(ext::decode("[3,1000,45,1920,1080,1,21,42,1,0,0,900,900,0,0,900,900]", 1001, nullptr, &reported));
  EXPECT_EQ(reported, 1000);
  auto other = ext::decode("[3,1100,0,4,46]", 1100);
  auto owner = ext::decode("[3,1100,0,4,45]", 1100);
  ASSERT_TRUE(other && owner);
  ext::window_binding_t binding {45, 11};
  EXPECT_FALSE(binding.release(*other));
  EXPECT_EQ(binding.target(45, true, 12), 11u);
  EXPECT_TRUE(binding.release(*owner));
  EXPECT_EQ(binding.target(45, true, 12), 0u);
  EXPECT_FALSE(ext::decode("[3,1100,0,4,0]", 1100));
  EXPECT_FALSE(ext::decode("[4,1100,0,4,45]", 1100));
}

TEST(VideoDomExtension, OffscreenReleaseKeepsOnlyOneLiveDocumentBindingForFourSeconds) {
  const auto sample = ext::decode("[3,1000,45,1920,1080,1,21,42,1,0,0,900,900,0,0,900,900]", 1000);
  ASSERT_TRUE(sample);
  auto first = *sample;
  first.bridge = 10;
  first.window = 11;
  first.pid = 12;
  first.sent_ms = 1000;
  const auto release = ext::decode("[3,1100,0,5]", 1100);
  ASSERT_TRUE(release);
  auto notice = *release;
  notice.sent_ms = 1100;
  notice.bridge = first.bridge;
  notice.pid = first.pid;
  ext::window_binding_t binding {first.document, first.window};
  binding.release(notice);
  ASSERT_EQ(notice.document, first.document);
  ASSERT_EQ(notice.window, first.window);
  notice.elements[0] = first.elements[0];
  const auto held = ext::released_packet(first, notice, 1100, true);
  EXPECT_FALSE(ext::valid(held));
  EXPECT_EQ(held.count, 0u);
  EXPECT_EQ(held.width, 0);
  EXPECT_EQ(held.elements[0].id, 0);
  EXPECT_EQ(held.frame_count, 0u);

  auto fresh = first;
  fresh.sent_ms = 1100 + ext::suspension_ms - 1;
  binding.expire(fresh.sent_ms);
  EXPECT_EQ(binding.target(first.document, true, 22), first.window);
  EXPECT_EQ(binding.target(first.document + 1, true, 22), 0u);
  EXPECT_TRUE(ext::accepts_window(held, fresh, 0, fresh.sent_ms, true));
  EXPECT_FALSE(ext::accepts_window(held, fresh, 0, fresh.sent_ms, false));
  ++fresh.bridge;
  EXPECT_FALSE(ext::accepts_window(held, fresh, 0, fresh.sent_ms, true));
  --fresh.bridge;
  ++fresh.pid;
  EXPECT_FALSE(ext::accepts_window(held, fresh, 0, fresh.sent_ms, true));
  --fresh.pid;
  ++fresh.window;
  EXPECT_FALSE(ext::accepts_window(held, fresh, 0, fresh.sent_ms, true));
  --fresh.window;
  ++fresh.document;
  EXPECT_FALSE(ext::accepts_window(held, fresh, 0, fresh.sent_ms, true));
  --fresh.document;
  EXPECT_FALSE(ext::accepts_window(held, fresh, 0, fresh.sent_ms + 1, true));
  binding.expire(fresh.sent_ms + 1);
  EXPECT_EQ(binding.target(first.document, true, 22), 0u);
  EXPECT_EQ(binding.target(first.document, false, first.window), first.window);
  EXPECT_TRUE(ext::accepts_window(held, fresh, first.window, fresh.sent_ms + 1, false));
}

TEST(VideoDomExtension, ASecondReleaseOrInvalidPreviousBindingCannotSuspend) {
  ext::packet_t previous {};
  previous.count = 1;
  previous.sent_ms = 1000;
  previous.pid = 12;
  previous.window = 11;
  previous.document = 45;
  previous.bridge = 10;
  auto notice = previous;
  notice.count = 0;
  notice.sent_ms = 1100;
  notice.release_reason = ext::no_visible_player;
  const auto held = ext::released_packet(previous, notice, 1100, true);
  ASSERT_EQ(held.window, previous.window);
  EXPECT_EQ(ext::released_packet(previous, notice, 1100, false).window, 0u);
  EXPECT_EQ(ext::released_packet(previous, notice, 1000 + ext::lifetime_ms + 1, true).window, 0u);
  ++notice.document;
  EXPECT_EQ(ext::released_packet(previous, notice, 1100, true).window, 0u);
  --notice.document;
  for (std::uint32_t reason = 0; reason < ext::release_reasons.size(); ++reason) {
    auto again = notice;
    again.release_reason = reason;
    again.sent_ms = 1200;
    ext::window_binding_t binding {previous.document, previous.window};
    binding.release(notice);
    binding.release(again);
    EXPECT_EQ(binding.target(previous.document, true, 22), 0u);
    const auto released = ext::released_packet(held, again, 1200, true);
    EXPECT_EQ(released.window, 0u);
    EXPECT_EQ(released.document, 0);
    auto incoming = previous;
    incoming.sent_ms = 1300;
    EXPECT_FALSE(ext::accepts_window(released, incoming, 0, 1300, true));
  }
}

TEST(VideoDomExtension, ContinuationOnlyRefreshesAnAlreadyBoundDocument) {
  bool continuation = false;
  auto packet = ext::decode("[4,1000,45,1920,1080,1,21,42,1,0,0,900,900,0,0,900,900]", 1000, &continuation);
  ASSERT_TRUE(packet);
  ASSERT_TRUE(continuation);
  EXPECT_EQ(packet->document, 45);
  EXPECT_EQ(packet->elements[0].rect, (probe::rect_t {0, 0, 900, 900}));
  const ext::window_binding_t empty;
  const ext::window_binding_t bound {45, 11};
  EXPECT_EQ(empty.target(45, continuation, 22), 0u);
  EXPECT_EQ(bound.target(45, continuation, 22), 11u);
  EXPECT_EQ(bound.target(46, continuation, 22), 0u);
  // A delayed focused sample cannot move the same document to a sibling window.
  EXPECT_EQ(bound.target(45, false, 22), 0u);
  EXPECT_EQ(bound.target(46, false, 22), 22u);
  ASSERT_TRUE(ext::decode("[3,1000,45,1920,1080,1,21,42,1,0,0,900,900,0,0,900,900]", 1000, &continuation));
  EXPECT_FALSE(continuation);
  EXPECT_FALSE(ext::decode("[4,1000,0,4]", 1000));
  EXPECT_FALSE(ext::decode("[4,1000,45,1920,1080,1,21,42,1,0,0,900,900]", 1000));
}

TEST(VideoDomExtension, BackgroundHeartbeatsCannotTakeOverOrReviveAReleasedSelection) {
  ext::packet_t first {};
  first.bridge = 10;
  first.window = 11;
  first.pid = 12;
  first.document = 13;
  first.count = 1;
  first.sent_ms = 1000;
  auto next = first;
  next.sent_ms = 1100;
  EXPECT_TRUE(ext::accepts_window(first, next, 22, 1100, true));
  EXPECT_FALSE(ext::accepts_window(first, next, 22, 1100, false));
  EXPECT_FALSE(ext::accepts_window({}, next, 22, 1100, true));
  EXPECT_FALSE(ext::accepts_window(first, next, 22, 1000 + ext::lifetime_ms + 1, true));
  auto released = first;
  released.count = 0;
  EXPECT_FALSE(ext::accepts_window(released, next, 22, 1100, true));
  ++next.bridge;
  EXPECT_FALSE(ext::accepts_window(first, next, 22, 1100, true));
  --next.bridge;
  ++next.document;
  EXPECT_FALSE(ext::accepts_window(first, next, 22, 1100, true));
  next.window = 22;
  EXPECT_TRUE(ext::accepts_window(first, next, 22, 1100, false));
  first.sent_ms = 1200;
  EXPECT_FALSE(ext::accepts_window(next, first, 22, 1200, true));
}

TEST(VideoDomExtension, RejectsMalformedStaleAndUnboundedReports) {
  EXPECT_TRUE(ext::decode("[1,1000,0]", 1000));
  const auto release = ext::decode("[2,1000,0,4]", 1000);
  ASSERT_TRUE(release);
  EXPECT_EQ(release->count, 0u);
  EXPECT_EQ(release->release_reason, 4u);
  EXPECT_FALSE(ext::valid(*release));
  EXPECT_FALSE(ext::decode("[2,1000,0,11]", 1000));
  EXPECT_FALSE(ext::decode("[2,1000,0,-1]", 1000));
  EXPECT_FALSE(ext::decode("[1,1000,0,4]", 1000));
  for (const auto line : {
         "[]", "[1,1000,0,]", "[1,1000,0,0,0]", "[1,1000,45,1920,1080,21,12]",
         "[2,1000,45,1920,1080,21,0,0,400,300]", "[1,650,45,1920,1080,21,0,0,400,300]",
         "[1,1001,45,1920,1080,21,0,0,400,300]", "[1,1000,45,1920,1080,21,0,0,400,0]",
         "[1,1000,45,1920,1080,21,0,0,400,300,21,0,0,300,200]",
         "[1,1000,45,1920,1080,0,0,0,400,300]", "[1,1000,45,1920,1080,21,0,0,999999,300]",
         "[1,1000,45,1920,1080,21,0,0,9999999999999999999999999,300]",
       }) {
    EXPECT_FALSE(ext::decode(line, 1000)) << line;
  }
  EXPECT_FALSE(ext::decode(std::string(3000, '0'), 1000));
}

TEST(VideoDomExtension, PictureFollowsWinningElementAndVerifiedScreenOrigin) {
  const auto sample = ext::decode(
    "[5,1000,45,3840,1956,2,"
    "19,7,1,0,0,400,300,0,0,400,300,0,0,400,300,"
    "21,42,1,277,284,2811,1709,277,284,2811,1709,277,453,2811,1540,"
    "3000,0,3400,300]", 1020);
  ASSERT_TRUE(sample);
  EXPECT_EQ(sample->frame_count, 1u);
  const auto selected = ext::select(*sample, {0, 0, 3840, 2088}, {0, 132, 3840, 2088}, false);
  ASSERT_TRUE(selected);
  EXPECT_EQ(selected->id, 21);
  EXPECT_EQ(selected->media_id, 42);
  EXPECT_EQ(selected->rect, (probe::rect_t {277, 416, 2811, 1841}));
  EXPECT_EQ(selected->picture, (probe::rect_t {277, 585, 2811, 1672}));
  EXPECT_FALSE(selected->clipped);
  EXPECT_FALSE(selected->fullscreen);
}

TEST(VideoDomExtension, FullscreenAndContinuedPlayersKeepIndependentPictureBounds) {
  bool continuation = false;
  auto fullscreen = ext::decode("[6,1000,45,1920,1080,1,21,42,1,0,0,1920,1080,0,0,1920,1080,240,0,1680,1080]",
                                1020, &continuation);
  ASSERT_TRUE(fullscreen && continuation);
  const probe::rect_t client {-1920, 0, 0, 1080};
  const auto selected = ext::select(*fullscreen, client, client, true);
  ASSERT_TRUE(selected && selected->fullscreen);
  EXPECT_EQ(selected->rect, client);
  EXPECT_EQ(selected->picture, (probe::rect_t {-1680, 0, -240, 1080}));
  auto clipped = ext::decode("[5,1000,45,1920,1080,1,21,42,5,100,-100,1380,620,100,0,1380,620,100,0,1380,540]",
                             1020, &continuation);
  ASSERT_TRUE(clipped && !continuation);
  const auto moved = ext::select(*clipped, browser, browser, false);
  ASSERT_TRUE(moved && moved->clipped);
  EXPECT_EQ(moved->picture, (probe::rect_t {100, 0, 1380, 540}));
  EXPECT_EQ(moved->cause, "buffering");
}

TEST(VideoDomExtension, UnavailableBoundsRemainUnknownAndCannotWidenVisibility) {
  for (const auto line : {"[3,1000,45,1920,1080,1,21,42,1,0,0,900,900,0,0,900,900]",
                          "[5,1000,45,1920,1080,1,21,42,1,0,0,900,900,0,0,900,900,0,0,0,0]",
                          "[5,1000,45,1920,1080,1,21,0,1,0,0,900,900,0,0,900,900,0,0,0,0]"}) {
    const auto report = ext::decode(line, 1020);
    ASSERT_TRUE(report);
    const auto selected = ext::select(*report, browser, browser, false);
    ASSERT_TRUE(selected);
    EXPECT_EQ(selected->picture, probe::rect_t {});
  }
  for (const auto line : {"[5,1000,0,5]", "[6,1000,0,5]", "[5,1000,45,1920,1080,1,21,42,1,0,0,900,900,0,0,900,900]",
                          "[5,1000,45,1920,1080,1,21,42,1,0,0,900,900,0,0,900,900,1,0,1,900]",
                          "[6,1000,45,1920,1080,1,21,42,1,0,0,900,900,0,0,900,700,0,0,900,701]",
                          "[5,1000,45,1920,1080,1,21,0,1,0,0,900,900,0,0,900,900,0,0,900,900]"}) {
    EXPECT_FALSE(ext::decode(line, 1020)) << line;
  }
}

TEST(VideoDomExtension, EmptyWinnerWithdrawsGeometryWithoutPromotingAnAdvert) {
  auto report = ext::decode(
    "[5,1000,45,1920,1080,2,"
    "21,42,1,0,-580,800,220,0,0,800,220,-1,-1,-1,-1,"
    "22,43,1,850,0,1250,300,850,0,1250,300,850,0,1250,300]", 1020);
  ASSERT_TRUE(report);
  ext::selection_detail_t detail;
  EXPECT_FALSE(ext::select(*report, browser, browser, false, &detail));
  EXPECT_EQ(detail.reason, "empty-picture");
  EXPECT_EQ(detail.visible, (probe::rect_t {0, 0, 800, 220}));
  EXPECT_TRUE(detail.known_clipped_player);
  // A credible embedded player still requires independent verification.
  report->frame_count = 1;
  report->frames[0] = {1400, 0, 1900, 500};
  EXPECT_FALSE(ext::select(*report, browser, browser, false, &detail));
  EXPECT_FALSE(detail.known_clipped_player);
  // The empty marker belongs only to the player which supplied it.
  report->pictures[0] = {0, 0, 800, 66};
  report->pictures[1] = ext::empty_picture;
  const auto selected = ext::select(*report, browser, browser, false, &detail);
  ASSERT_TRUE(selected);
  EXPECT_EQ(selected->id, 21);
  EXPECT_EQ(selected->picture, report->pictures[0]);
}

TEST(VideoDomExtension, PosterCannotClaimFullscreenBeforeOrAfterPreloading) {
  bool continuation = false;
  auto report = ext::decode("[6,1000,45,1920,1080,1,21,0,1,0,0,1920,1080,0,0,1920,1080,-1,-1,-1,-1]",
                            1020, &continuation);
  ASSERT_TRUE(report && continuation);
  ext::selection_detail_t detail;
  for (const auto media : {0, 42}) {
    report->elements[0].media_id = media;
    EXPECT_FALSE(ext::select(*report, browser, browser, true, &detail));
    EXPECT_TRUE(detail.known_clipped_player);
  }
  report->pictures[0] = {0, 200, 1920, 880};
  const auto selected = ext::select(*report, browser, browser, true, &detail);
  ASSERT_TRUE(selected && selected->fullscreen);
  EXPECT_EQ(selected->picture, report->pictures[0]);
  report->pictures[0] = {-1, -1, -1, 0};
  EXPECT_FALSE(ext::valid(*report));
  report->pictures[0] = {-2, -2, -2, -2};
  EXPECT_FALSE(ext::valid(*report));
}

TEST(VideoDomExtension, AccessibilityCanVerifyAnotherFrameButCannotRestoreTheCoveredPlayer) {
  auto report = ext::decode(
    "[6,1000,45,1920,980,1,"
    "21,42,1,100,-100,1300,700,100,0,1300,600,-1,-1,-1,-1,"
    "1400,0,1900,500]", 1020);
  ASSERT_TRUE(report);
  constexpr probe::rect_t client {-1920, 0, 0, 1080};
  constexpr probe::rect_t viewport {-1920, 100, 0, 1080};
  ext::selection_detail_t detail;
  EXPECT_FALSE(ext::select(*report, client, viewport, false, &detail));
  EXPECT_FALSE(detail.known_clipped_player);
  EXPECT_TRUE(ext::matches_empty_player(*report, client, viewport, {-1820, 100, -620, 700}));
  EXPECT_TRUE(ext::matches_empty_player(*report, client, viewport, {-1821, 100, -620, 800}));
  EXPECT_FALSE(ext::matches_empty_player(*report, client, viewport, {-520, 100, -20, 600}));
  EXPECT_FALSE(ext::matches_empty_player(*report, client, viewport, {-1700, 110, -700, 550}));
  EXPECT_TRUE(ext::matches_empty_player(*report, client, viewport, {-1820, 100, -620, 700}, true));
  report->frames[0] = {100, 0, 1300, 600};
  EXPECT_FALSE(ext::matches_empty_player(*report, client, viewport, {-1820, 100, -620, 700}, true));
  EXPECT_TRUE(ext::matches_empty_player(*report, client, viewport, {-1820, 100, -620, 700}, false));
  EXPECT_FALSE(ext::matches_empty_player(*report, client, client, {-1820, 0, -620, 600}));
  report->pictures[0] = {};
  EXPECT_FALSE(ext::matches_empty_player(*report, client, viewport, {-1820, 100, -620, 700}));
}

TEST(VideoDomExtension, SameSizedEmbeddedReplacementRequiresBothDocumentAndFrameEvidence) {
  auto report = ext::decode(
    "[5,1000,45,1920,1080,1,21,42,1,0,0,1920,1080,0,0,1920,1080,-1,-1,-1,-1,0,0,1920,1080]", 1020);
  ASSERT_TRUE(report);
  ext::selection_detail_t detail;
  EXPECT_FALSE(ext::select(*report, browser, browser, true, &detail));
  EXPECT_FALSE(detail.known_clipped_player);
  EXPECT_TRUE(ext::matches_empty_player(*report, browser, browser, browser, false));
  EXPECT_FALSE(ext::matches_empty_player(*report, browser, browser, browser, true));
  struct observed_t {
    probe::video_candidate_t geometry;
    probe::video_path_t path;
  };
  for (const auto fullscreen : {false, true}) {
    for (const auto rect : {browser, probe::rect_t {40, 50, 900, 700}}) {
      report->elements[0].rect = report->elements[0].visible = report->frames[0] = rect;
      std::array<observed_t, 2> players {{{candidate(21, rect), {}}, {candidate(99, rect), {}}}};
      ext::resolve_embedded_replacement(*report, browser, browser, players);
      EXPECT_TRUE(players[0].geometry.available);
      players[1].path.embedded_document = true;
      ext::resolve_embedded_replacement(*report, browser, browser, players);
      const std::array ranked {players[0].geometry, players[1].geometry};
      const auto chosen = probe::select_authority_candidate(ranked, browser, 1, fullscreen);
      ASSERT_TRUE(chosen.index);
      EXPECT_EQ(ranked[*chosen.index].unique_id, 99);
    }
  }
  report->elements[0].rect = report->elements[0].visible = browser;
  report->frame_count = 0;
  EXPECT_FALSE(ext::select(*report, browser, browser, true, &detail));
  EXPECT_TRUE(detail.known_clipped_player);
  EXPECT_TRUE(ext::matches_empty_player(*report, browser, browser, browser, true));
}

TEST(VideoDomExtension, FinalRendererClipCannotExpandALostPictureToThePlayer) {
  const auto report = ext::decode("[5,1000,45,1920,1081,1,21,42,1,0,0,1920,1081,0,0,1920,1081,0,1080,1920,1081]", 1020);
  ASSERT_TRUE(report);
  ext::selection_detail_t detail;
  EXPECT_FALSE(ext::select(*report, browser, browser, true, &detail));
  EXPECT_EQ(detail.reason, "empty-picture");
  EXPECT_TRUE(detail.known_clipped_player);
}

TEST(VideoDomExtension, LoadingAndReadyClipsShareTheSelectedPlayer) {
  EXPECT_TRUE(ext::decode("[2,1000,0]", 1000));
  EXPECT_FALSE(ext::decode("[2,1000,45,1920,980,21,-1,100,50,1300,725]", 1000));
  const auto loading = ext::decode("[2,1000,45,1920,980,21,0,100,50,1300,725]", 1000);
  const auto ready = ext::decode("[2,1000,45,1920,980,21,42,100,50,1300,725]", 1000);
  ASSERT_TRUE(loading);
  ASSERT_TRUE(ready);
  constexpr probe::rect_t client {0, 0, 1920, 1080};
  constexpr probe::rect_t viewport {0, 100, 1920, 1080};
  const auto before = ext::select(*loading, client, viewport, false);
  const auto after = ext::select(*ready, client, viewport, false);
  ASSERT_TRUE(before);
  ASSERT_TRUE(after);
  EXPECT_EQ(before->id, after->id);
  EXPECT_EQ(before->rect, after->rect);
  EXPECT_EQ(before->media_id, 0);
  EXPECT_EQ(after->media_id, 42);
}

TEST(VideoDomExtension, BufferingRequiresAnIdentifiedClipAndPreservesItsGeometry) {
  const auto report = ext::decode("[3,1000,45,1920,1080,1,21,42,5,0,0,900,900,0,0,900,900]", 1000);
  ASSERT_TRUE(report);
  const auto selected = ext::select(*report, browser, browser, false);
  ASSERT_TRUE(selected);
  EXPECT_EQ(selected->id, 21);
  EXPECT_EQ(selected->media_id, 42);
  EXPECT_EQ(selected->cause, "buffering");
  EXPECT_EQ(selected->rect, (probe::rect_t {0, 0, 900, 900}));
  EXPECT_FALSE(ext::decode("[3,1000,45,1920,1080,1,21,0,5,0,0,900,900,0,0,900,900]", 1000));
}

TEST(VideoDomExtension, MonitorViewportRequiresMatchingPhysicalSizeAndVerifiedFullscreen) {
  const auto report = ext::decode("[3,1000,45,3840,2160,1,21,42,1,0,0,3840,2160,0,0,3840,2160]", 1000);
  ASSERT_TRUE(report);
  constexpr probe::rect_t monitor {-3840, 0, 0, 2160};
  EXPECT_FALSE(ext::fullscreen_viewport(*report, monitor, false));
  EXPECT_FALSE(ext::fullscreen_viewport(*report, browser, true));
  EXPECT_FALSE(ext::fullscreen_viewport(*report, {-3840, 0, 0, 2157}, true));
  EXPECT_TRUE(ext::fullscreen_viewport(*report, monitor, true));
  const auto selected = ext::select(*report, monitor, monitor, true);
  ASSERT_TRUE(selected);
  EXPECT_TRUE(selected->fullscreen);
  EXPECT_EQ(selected->rect, monitor);
  EXPECT_EQ(selected->media_id, 42);
}

TEST(VideoDomExtension, CssClipLimitsAuthorityWithoutRerankingOrClaimingFullscreen) {
  const auto packet = ext::decode(
    "[3,1000,45,1920,1080,2,21,42,3,0,0,1920,1080,100,80,960,700,22,43,1,0,0,1200,800,0,0,1200,800]", 1000);
  ASSERT_TRUE(packet);
  constexpr probe::rect_t desktop {-1920, 0, 0, 1080};
  for (const bool fullscreen : {false, true}) {
    const auto selected = ext::select(*packet, desktop, desktop, fullscreen);
    ASSERT_TRUE(selected);
    EXPECT_EQ(selected->id, 21);
    EXPECT_EQ(selected->media_id, 42);
    EXPECT_EQ(selected->cause, "route");
    EXPECT_EQ(selected->rect, (probe::rect_t {-1820, 80, -960, 700}));
    EXPECT_FALSE(selected->fullscreen);
  }
  auto strip = *packet;
  strip.elements[0].visible = {0, 0, 1920, 150};
  EXPECT_FALSE(ext::select(strip, browser, browser, false));
  EXPECT_FALSE(ext::select(strip, browser, browser, true));
  strip.elements[0].visible = {0, 0, 100, 100};
  EXPECT_FALSE(ext::select(strip, browser, browser, false));
}

TEST(VideoDomExtension, RejectsUntrustedClipsOutsidePlayerOrViewport) {
  EXPECT_TRUE(ext::decode("[3,1000,0,6]", 1000));
  for (const auto record : {
         "[3,1000,45,1920,1080,1,21,42,1,10,10,900,900,0,10,900,900]",
         "[3,1000,45,1920,1080,1,21,42,1,-10,0,900,900,-5,0,900,900]",
         "[3,1000,45,1920,1080,1,21,42,1,0,0,900,900,0,10,900,10]",
         "[3,1000,45,1920,1080,1,21,42,1,0,0,900,900]",
         "[3,1000,45,1920,1080,1,21,-1,1,0,0,900,900,0,0,900,900]",
         "[3,1000,45,1920,1080,1,21,42,6,0,0,900,900,0,0,900,900]",
         "[3,1000,45,1920,1080,1,21,42,1,0,0,900,900,0,0,900,900,10,10,200,1200]",
         "[3,1000,45,1920,1080,1,21,42,1,0,0,900,900,0,0,900,900,10,10,200]",
         "[3,1000,45,1920,1080,2,21,42,1,0,0,900,900,0,0,900,900]",
       }) {
    EXPECT_FALSE(ext::decode(record, 1000)) << record;
  }
}

TEST(VideoDomExtension, EmbeddedFrameIsCheckedAgainstTheSelectedVisiblePlayer) {
  auto report = ext::decode("[3,1000,45,1920,1080,1,21,42,2,0,0,1100,720,0,0,900,720,920,0,1500,600]", 1000);
  ASSERT_TRUE(report);
  ext::selection_detail_t detail;
  EXPECT_TRUE(ext::select(*report, browser, browser, false, &detail));
  for (const auto frame : std::array {
         probe::rect_t {899, 0, 1400, 500},  // one-pixel overlap
         probe::rect_t {850, 0, 1400, 500},  // only the edge overlaps
         probe::rect_t {910, 0, 1810, 800}, // larger than visible, smaller than full
       }) {
    report->frames[0] = frame;
    EXPECT_TRUE(ext::select(*report, browser, browser, false, &detail));
  }
  report->frames[0] = {400, 0, 1100, 500};
  EXPECT_FALSE(ext::select(*report, browser, browser, false, &detail));
  EXPECT_EQ(detail.reason, "competing-iframe");
  EXPECT_EQ(detail.overlap, (probe::rect_t {400, 0, 900, 500}));
  report->frames[0] = {950, 0, 1900, 1000};
  EXPECT_FALSE(ext::select(*report, browser, browser, false, &detail));
  EXPECT_EQ(detail.reason, "competing-iframe");
  EXPECT_FALSE(probe::rect_valid(detail.overlap));
  report->frames[0] = {800, 100, 1050, 200};
  EXPECT_TRUE(ext::select(*report, browser, browser, false, &detail));
}

TEST(VideoDomExtension, LabScrollKeepsHalfVisiblePlayerAndWaitsForRecoveryWithoutRescanning) {
  constexpr probe::rect_t client {0, 0, 3840, 2088};
  constexpr probe::rect_t viewport {0, 132, 3840, 2088};
  auto packet = ext::decode("[3,1000,45,3840,1956,1,21,42,1,277,284,2811,1709,277,284,2811,1709]", 1000);
  ASSERT_TRUE(packet);
  for (long height : {1425, 751, 728, 713, 712, 700, 634, 633, 350, 100, 634, 728, 1425}) {
    SCOPED_TRACE(height);
    auto &video = packet->elements[0];
    video.rect = {277, height - 1425, 2811, height};
    video.visible = {277, 0, 2811, height};
    ext::selection_detail_t detail;
    const auto selected = ext::select(*packet, client, viewport, false, &detail);
    const bool usable = height >= 634;
    ASSERT_EQ(selected.has_value(), usable);
    EXPECT_EQ(detail.known_clipped_player, !usable);
    const probe::rect_t full {277, 132 + height - 1425, 2811, 132 + height};
    const probe::rect_t visible {277, 132, 2811, 132 + height};
    EXPECT_EQ(probe::windowed_cache_refresh_matches(full, visible, client, viewport, full), usable);
    if (selected) {
      EXPECT_EQ(selected->rect, visible);
      EXPECT_EQ(selected->media_id, 42);
      EXPECT_EQ(selected->clipped, height < 1425);
    } else {
      EXPECT_EQ(detail.visible, visible);
      EXPECT_EQ(detail.player, full);
      EXPECT_EQ(detail.reason, height == 100 ? "below-minimum-area" : "clipped-strip");
    }
  }
  packet->elements[0].visible = {277, 0, 2811, 300};
  packet->frames[0] = {1000, 0, 2500, 800};
  packet->frame_count = 1;
  ext::selection_detail_t detail;
  EXPECT_FALSE(ext::select(*packet, client, viewport, false, &detail));
  EXPECT_FALSE(detail.known_clipped_player);
}

TEST(VideoDomExtension, ScrollUpAndBackMatchesAccessibilitySelection) {
  for (long top : {100, -300, -500, -690, -300, 100}) {
    const probe::rect_t full {100, top, 1380, top + 720};
    const auto visible = probe::windowed_video_viewport(browser, browser, full);
    ASSERT_TRUE(visible);
    auto report = ext::decode("[3,1000,45,1920,1080,1,21,42,1,100,100,1380,820,100,100,1380,820]", 1000);
    ASSERT_TRUE(report);
    report->elements[0].rect = full;
    report->elements[0].visible = *visible;
    const auto actual = ext::select(*report, browser, browser, false);
    std::array candidates {candidate(21, full)};
    candidates[0].visible_rect = *visible;
    const auto expected = probe::selection_authority_rect(candidates, probe::select_authority_candidate(candidates, browser), browser);
    ASSERT_EQ(actual.has_value(), expected.has_value());
    ASSERT_EQ(actual.has_value(), top >= -300);
    if (actual) {
      EXPECT_EQ(actual->rect, *expected);
      EXPECT_EQ(actual->media_id, 42);
    }
  }
}

TEST(VideoDomExtension, MapsZoomedPhysicalRectangleOnNegativeDesktop) {
  const auto report = ext::decode("[1,1000,45,1920,980,21,100,50,1300,725,27,1500,20,1900,320]", 1020);
  ASSERT_TRUE(report);
  constexpr probe::rect_t client {-1920, 0, 0, 1080};
  const auto chosen = ext::select(*report, client, {-1920, 100, 0, 1080}, false);
  ASSERT_TRUE(chosen);
  EXPECT_EQ(chosen->id, 21);
  EXPECT_EQ(chosen->rect, (probe::rect_t {-1820, 150, -620, 825}));
  EXPECT_FALSE(chosen->fullscreen);
  EXPECT_FALSE(ext::select(*report, client, client, false));
  EXPECT_FALSE(ext::select(*report, client, {-1910, 100, 10, 1080}, false));
}

TEST(VideoDomExtension, PreservesAmbiguityClippingAndFullscreenRules) {
  const auto tied = ext::decode("[1,1000,1,1920,1080,1,0,0,960,540,2,960,0,1920,540]", 1000);
  ASSERT_TRUE(tied);
  EXPECT_FALSE(ext::select(*tied, browser, browser, false));
  const auto strip = ext::decode("[1,1000,1,1920,1080,1,0,-880,1920,200]", 1000);
  ASSERT_TRUE(strip);
  EXPECT_FALSE(ext::select(*strip, browser, browser, false));
  const auto full = ext::decode("[1,1000,1,1920,1080,1,0,0,1920,1080]", 1000);
  ASSERT_TRUE(full);
  const auto screen = ext::select(*full, browser, browser, true);
  ASSERT_TRUE(screen);
  EXPECT_TRUE(screen->fullscreen);
  EXPECT_EQ(screen->rect, browser);
}

TEST(VideoDomProbeLogic, BrowserTabSwitchVetoesAnExactRefreshDuringCensus) {
  using event = probe::page_event_e;
  for (const auto change : {
         probe::changes_page(event::tab_selected, true, true, {}),
         probe::changes_page(event::renderer_hidden, true, false, L"Chrome_RenderWidgetHostHWND"),
       }) {
    ASSERT_TRUE(change);
    const auto policy = probe::machine_event_policy({.foreground = 1}, {.foreground = 1u + change});
    EXPECT_TRUE(policy.discard_completed_scan);
    const auto refresh = probe::cached_refresh_policy(probe::cached_selection_phase_e::established, true, policy);
    EXPECT_FALSE(refresh.retain_selection);
    EXPECT_FALSE(refresh.publish_ok);
  }
}

TEST(VideoDomProbeLogic, PageControlsAndBackgroundTabsDoNotRevokeVideo) {
  using event = probe::page_event_e;
  EXPECT_FALSE(probe::changes_page(event::tab_selected, true, false, {}));
  EXPECT_FALSE(probe::changes_page(event::tab_selected, false, true, {}));
  EXPECT_FALSE(probe::changes_page(event::renderer_hidden, true, false, L"Chrome_WidgetWin_1"));
  EXPECT_FALSE(probe::changes_page(event::renderer_hidden, false, false, L"Chrome_RenderWidgetHostHWND"));
  EXPECT_FALSE(probe::changes_page(event::other, true, false, L"Chrome_RenderWidgetHostHWND"));
}

TEST(VideoDomProbeLogic, SmallLeafFilterRequiresReliableBoundsAndAnOrdinaryLeaf) {
  const probe::rect_t small {30, 40, 130, 70};
  EXPECT_TRUE(probe::skip_leaf_metadata(0, true, small, browser, 1));
  EXPECT_FALSE(probe::skip_leaf_metadata(1, true, small, browser, 1));
  EXPECT_FALSE(probe::skip_leaf_metadata(-1, true, small, browser, 1));
  EXPECT_FALSE(probe::skip_leaf_metadata(0, false, small, browser, 1));
  EXPECT_FALSE(probe::skip_leaf_metadata(0, true, std::nullopt, browser, 1));
  EXPECT_FALSE(probe::skip_leaf_metadata(0, true, probe::rect_t {}, browser, 1));
  EXPECT_FALSE(probe::skip_leaf_metadata(0, true, small, {}, 1));
}

TEST(VideoDomProbeLogic, SmallLeafFilterKeepsThresholdClippedAndFullscreenCandidates) {
  // 1920 x 54 is exactly five percent of the browser.
  EXPECT_TRUE(probe::skip_leaf_metadata(0, true, probe::rect_t {0, 0, 1920, 53}, browser, 1));
  EXPECT_FALSE(probe::skip_leaf_metadata(0, true, probe::rect_t {0, 0, 1920, 54}, browser, 1));
  EXPECT_FALSE(probe::skip_leaf_metadata(0, true, probe::rect_t {0, -1070, 1920, 10}, browser, 1));
  EXPECT_FALSE(probe::skip_leaf_metadata(0, true, browser, browser, 1));
  EXPECT_FALSE(probe::skip_leaf_metadata(0, true, probe::rect_t {1, 1, 2, 2}, {0, 0, 3, 3}, 1));
}

TEST(VideoDomProbeLogic, BusyDocumentRetriesHaveOneBoundedBudgetPerCensus) {
  EXPECT_FALSE(probe::retry_busy_document(false, false, 0));
  EXPECT_FALSE(probe::retry_busy_document(true, true, 0));
  unsigned attempts = 0;
  while (attempts < 10 && probe::retry_busy_document(true, false, attempts)) {
    ++attempts;
  }
  EXPECT_EQ(attempts, 5u);
  EXPECT_EQ(probe::document_retry_delay * attempts, std::chrono::milliseconds(100));
  EXPECT_FALSE(probe::retry_busy_document(true, false, attempts));
}

TEST(VideoDomProbeLogic, ReturningTabSkipsOutgoingPageEvenAtIdenticalGeometry) {
  probe::tab_history_t history;
  history.remember({1, 2, -10, -11, browser, browser, false, {{3, 5, 6}, 2}});
  history.remember({1, 2, -20, -21, browser, browser, false, {{3, 5, 6}, 2}});
  unsigned attempts = 0;
  EXPECT_TRUE(history.find(1, 2, -20, browser, {}, [&](const auto &hint) {
    ++attempts;
    EXPECT_EQ(hint.document, -10);
    EXPECT_EQ(hint.path.children, (std::vector<long> {3, 5, 6}));
    EXPECT_FALSE(hint.matches(-20, -21, browser, browser, false));
    EXPECT_FALSE(hint.matches(-10, -12, browser, browser, false));
    EXPECT_FALSE(hint.matches(-10, -11, browser, {0, 0, 640, 360}, false));
    EXPECT_FALSE(hint.matches(-10, -11, browser, browser, true));
    return hint.matches(-10, -11, browser, browser, false);
  }));
  EXPECT_EQ(attempts, 1u);
}

TEST(VideoDomProbeLogic, ReturningTabRejectsStaleForeignAndUnverifiablePaths) {
  probe::tab_history_t history;
  history.remember({1, 2, -10, -11, browser, browser, false, {{3, 5}, 1}});
  const auto accept = [](const auto &) { return true; };
  EXPECT_FALSE(history.find(1, 2, -10, browser, {}, accept));
  EXPECT_FALSE(history.find(2, 2, 0, browser, {}, accept));
  EXPECT_FALSE(history.find(1, 3, 0, browser, {}, accept));
  EXPECT_FALSE(history.find(1, 2, 0, {0, 0, 640, 360}, {}, accept));
  EXPECT_FALSE(history.find(1, 2, 0, browser, std::chrono::steady_clock::time_point {} + std::chrono::seconds(1), accept));
  EXPECT_FALSE(history.find(1, 2, 0, browser, {}, [](const auto &) { return false; }));
  history.remember({1, 2, -10, -12, browser, browser, false, {{3}, 1}});
  EXPECT_FALSE(history.find(1, 2, 0, browser, {}, accept));
}

TEST(VideoDomProbeLogic, ScrollLookupKeepsOnlyAPathAndRequiresTheSameLivePlayer) {
  using namespace std::chrono_literals;
  const auto now = std::chrono::steady_clock::now();
  probe::tab_history_t history;
  history.remember({1, 2, -10, -11, browser, browser, false, {{3, 5, 6}, 2, true}, now});
  probe::scroll_lookup_t scroll;
  ASSERT_TRUE(history.find(1, 2, 0, browser, now, [&](const auto &hint) {
    return scroll.arm(hint, 7, 100, now);
  }));
  history.forget_documents(1, std::array {-10L});
  EXPECT_FALSE(history.find(1, 2, 0, browser, now, [](const auto &) { return true; }));
  EXPECT_EQ(scroll.hint.viewport, probe::rect_t {});
  EXPECT_EQ(scroll.hint.path.children, (std::vector<long> {3, 5, 6}));
  EXPECT_TRUE(scroll.same_root(1, 2, browser));
  EXPECT_FALSE(scroll.same_root(3, 2, browser));
  EXPECT_FALSE(scroll.same_root(1, 3, browser));
  EXPECT_FALSE(scroll.same_root(1, 2, {}));
  const probe::rect_t moved {160, 270, 960, 720};
  EXPECT_TRUE(scroll.matches(-10, -11, browser, moved, false));
  EXPECT_FALSE(scroll.matches(-10, -11, browser, {}, false));
  EXPECT_FALSE(scroll.matches(-10, -11, browser, moved, true));
  EXPECT_FALSE(scroll.matches(-10, -12, browser, moved, false));
  EXPECT_FALSE(scroll.matches(-20, -11, browser, moved, false));
  EXPECT_FALSE(scroll.matches(-10, -11, {}, moved, false));
}

TEST(VideoDomProbeLogic, ScrollLookupIsBoundedByActivityTimeAndPageGeneration) {
  using namespace std::chrono_literals;
  const auto now = std::chrono::steady_clock::now();
  probe::scroll_lookup_t scroll;
  const probe::tab_hint_t hint {1, 2, -10, -11, browser, browser, false, {{3, 5}, 1, true}, now};
  ASSERT_TRUE(scroll.arm(hint, 7, 100, now));
  EXPECT_TRUE(scroll.active(7, now + 4s));
  EXPECT_FALSE(scroll.active(8, now + 4s));
  EXPECT_FALSE(scroll.active(7, now + 5s));
  EXPECT_FALSE(scroll.due(7, 100, now));
  EXPECT_TRUE(scroll.due(7, 101, now));
  EXPECT_FALSE(scroll.due(7, 102, now + 199ms));
  EXPECT_TRUE(scroll.due(7, 102, now + 200ms));
  EXPECT_FALSE(scroll.due(7, 102, now + 1s));
  EXPECT_FALSE(scroll.due(7, 103, now + 5s));
  EXPECT_FALSE(scroll.same_root(1, 2, browser));
  ASSERT_TRUE(scroll.arm(hint, 8, 103, now));
  EXPECT_FALSE(scroll.due(9, 104, now + 1ms));
  EXPECT_FALSE(scroll.due(8, 105, now + 2ms));
}

TEST(VideoDomProbeLogic, ScrollLookupCannotPreemptACensusWithAnotherPlayer) {
  const auto now = std::chrono::steady_clock::now();
  probe::tab_hint_t hint {1, 2, -10, -11, browser, browser, false, {{3, 5}, 1}, now};
  probe::scroll_lookup_t scroll;
  EXPECT_FALSE(scroll.arm(hint, 7, 100, now));
  hint.path.sole_windowed_player = true;
  hint.fullscreen = true;
  EXPECT_FALSE(scroll.arm(hint, 7, 100, now));
  hint.fullscreen = false;
  ASSERT_TRUE(scroll.arm(hint, 7, 100, now));
  scroll.observe_candidate(-10, -11);
  EXPECT_TRUE(scroll.active(7, now));
  scroll.observe_candidate(-10, -12);
  EXPECT_FALSE(scroll.due(7, 101, now));
  ASSERT_TRUE(scroll.arm(hint, 7, 100, now));
  scroll.observe_candidate(-20, -11);
  EXPECT_FALSE(scroll.due(7, 101, now));
}

TEST(VideoDomProbeLogic, ResampleOnlyTheChangedVerifiedPlayerAndRankTheEntirePage) {
  const auto live = candidate(-11, {100, 100, 1100, 800});
  const auto needs_refresh = [&](const auto &seen, long document) {
    return probe::needs_player_resample(seen, document, -10, live.unique_id, live.element_rect, live.visible_rect);
  };
  auto earlier = live;
  EXPECT_FALSE(needs_refresh(earlier, -10));
  earlier.visible_rect.top += 100;
  EXPECT_TRUE(needs_refresh(earlier, -10));
  EXPECT_FALSE(needs_refresh(earlier, -20));
  earlier = live;
  earlier.available = false;
  EXPECT_TRUE(needs_refresh(earlier, -10));
  const auto competitor = candidate(-12, {0, 0, 1200, 800});
  EXPECT_FALSE(needs_refresh(competitor, -10));
  const std::array both {live, competitor};
  EXPECT_EQ(probe::select_authority_candidate(both, browser).index, 1u);
  const std::array tied {live, candidate(-12, live.element_rect)};
  EXPECT_EQ(probe::select_authority_candidate(tied, browser).reason, probe::selection_reason_e::ambiguous);
}

TEST(VideoDomProbeLogic, NegativeCensusKeepsUnvisitedTabsAndRevokesInspectedDocuments) {
  probe::tab_history_t history;
  history.remember({1, 2, -10, -11, browser, browser, false, {{3, 5}, 1}});
  history.remember({1, 2, -20, -21, browser, browser, false, {{3, 5}, 1}});
  history.remember({2, 2, -10, -11, browser, browser, false, {{3, 5}, 1}});
  const auto can_find = [&](std::uintptr_t window, long document) {
    return history.find(window, 2, 0, browser, {}, [&](const auto &hint) {
      return hint.document == document;
    });
  };
  // A third, non-video page shares the window with both paused videos.
  history.forget_documents(1, std::array {-30L, -31L});
  EXPECT_TRUE(can_find(1, -10));
  EXPECT_TRUE(can_find(1, -20));
  // A video disappearing from a nested document retires only that hint.
  history.forget_documents(1, std::array {-30L, -10L});
  EXPECT_FALSE(can_find(1, -10));
  EXPECT_TRUE(can_find(1, -20));
  EXPECT_TRUE(can_find(2, -10));
}

TEST(VideoDomProbeLogic, ReturningTabHistoryReplacesVideoAndBoundsCapacity) {
  probe::tab_history_t history;
  for (long i = 1; i <= 5; ++i) {
    history.remember({1, 2, -i, -10, browser, browser, false, {{3, 5}, 1}});
  }
  history.remember({1, 2, -5, -20, browser, browser, false, {{3, 6}, 1}});
  std::vector<long> videos;
  EXPECT_FALSE(history.find(1, 2, 0, browser, {}, [&](const auto &hint) {
    videos.push_back(hint.video);
    return false;
  }));
  EXPECT_EQ(videos, (std::vector<long> {-20, -10, -10, -10}));
}

TEST(VideoDomProbeLogic, ObjectChurnBetweenScansPreservesStableSemanticsAndRequestsAudit) {
  const auto policy = probe::machine_event_policy(
    {.foreground = 4, .object = 100},
    {.foreground = 4, .object = 103}
  );

  EXPECT_FALSE(policy.discard_completed_scan);
  EXPECT_FALSE(policy.invalidate_semantic_state);
  EXPECT_TRUE(policy.request_follow_up_audit);
}

TEST(VideoDomProbeLogic, ObjectChurnDuringCompleteScanDoesNotDiscardObservation) {
  const auto policy = probe::machine_event_policy(
    {.foreground = 9, .object = 200},
    {.foreground = 9, .object = 201}
  );

  EXPECT_FALSE(policy.discard_completed_scan);
  EXPECT_FALSE(policy.invalidate_semantic_state);
  EXPECT_TRUE(policy.request_follow_up_audit);
}

TEST(VideoDomProbeLogic, ForegroundChangeDiscardsObservationAndSemanticStability) {
  const auto policy = probe::machine_event_policy(
    {.foreground = 12, .object = 300},
    {.foreground = 13, .object = 300}
  );

  EXPECT_TRUE(policy.discard_completed_scan);
  EXPECT_TRUE(policy.invalidate_semantic_state);
  EXPECT_TRUE(policy.request_follow_up_audit);
}

TEST(VideoDomProbeLogic, NoMachineEventsNeedNoFollowUpAudit) {
  const auto policy = probe::machine_event_policy(
    {.foreground = 20, .object = 400},
    {.foreground = 20, .object = 400}
  );

  EXPECT_FALSE(policy.discard_completed_scan);
  EXPECT_FALSE(policy.invalidate_semantic_state);
  EXPECT_FALSE(policy.request_follow_up_audit);
}

TEST(VideoDomProbeLogic, CompleteUniqueCensusStagesUnpublishedProvisionalSelection) {
  const probe::selection_t selection {
    .index = 0,
    .reason = probe::selection_reason_e::single,
  };

  const auto policy = probe::complete_census_policy(selection, false);
  EXPECT_TRUE(policy.stage_selection);
  EXPECT_FALSE(policy.revoke_cached_selection);
  EXPECT_EQ(policy.phase, probe::cached_selection_phase_e::provisional);
  EXPECT_FALSE(policy.publish_ok);
}

TEST(VideoDomProbeLogic, MatchingEstablishedSelectionRetainsEstablishedAuthority) {
  const probe::selection_t selection {
    .index = 1,
    .reason = probe::selection_reason_e::largest,
  };

  const auto policy = probe::complete_census_policy(selection, true);
  EXPECT_TRUE(policy.stage_selection);
  EXPECT_FALSE(policy.revoke_cached_selection);
  EXPECT_EQ(policy.phase, probe::cached_selection_phase_e::established);
  EXPECT_TRUE(policy.publish_ok);
}

TEST(VideoDomProbeLogic, SmallerVideoInPageAuditDoesNotInterruptRestagedWindowedPlayer) {
  const auto player = candidate(-6130, {137, 442, 1220, 1051});
  const auto preview = candidate(-6140, {1300, 300, 1800, 600});
  const auto restaged = probe::select_authority_candidate(std::array {player}, browser);
  const auto audited = probe::select_authority_candidate(std::array {preview, player}, browser);
  ASSERT_EQ(restaged.reason, probe::selection_reason_e::single);
  ASSERT_EQ(audited.reason, probe::selection_reason_e::largest);
  ASSERT_EQ(audited.index, 1u);
  const auto windowed = probe::semantic_selection_reason(restaged.reason);
  EXPECT_EQ(probe::semantic_selection_reason(audited.reason), windowed);
  EXPECT_NE(probe::semantic_selection_reason(probe::selection_reason_e::fullscreen), windowed);

  const auto rival = candidate(-6150, player.element_rect);
  const auto tied = probe::select_authority_candidate(std::array {player, rival}, browser);
  EXPECT_EQ(tied.reason, probe::selection_reason_e::ambiguous);
  EXPECT_NE(probe::semantic_selection_reason(tied.reason), windowed);
  EXPECT_TRUE(probe::complete_census_policy(tied, true).revoke_cached_selection);
}

TEST(VideoDomProbeLogic, CompleteNegativeOrAmbiguousCensusRevokesCachedSelection) {
  for (const auto selection : std::array {
         probe::selection_t {},
         probe::selection_t {.reason = probe::selection_reason_e::ambiguous},
       }) {
    const auto policy = probe::complete_census_policy(selection, false);
    EXPECT_FALSE(policy.stage_selection);
    EXPECT_TRUE(policy.revoke_cached_selection);
    EXPECT_FALSE(policy.publish_ok);
  }
}

TEST(VideoDomProbeLogic, NextTickExactRefreshPromotesProvisionalSelection) {
  const auto policy = probe::cached_refresh_policy(
    probe::cached_selection_phase_e::provisional,
    true,
    probe::machine_event_policy({.foreground = 3, .object = 8},
                                {.foreground = 3, .object = 8})
  );

  EXPECT_TRUE(policy.retain_selection);
  EXPECT_EQ(policy.next_phase, probe::cached_selection_phase_e::established);
  EXPECT_TRUE(policy.publish_ok);
  EXPECT_FALSE(policy.request_follow_up_audit);
}

TEST(VideoDomProbeLogic, FailedExactRefreshDropsProvisionalSelection) {
  const auto policy = probe::cached_refresh_policy(
    probe::cached_selection_phase_e::provisional,
    false,
    {}
  );

  EXPECT_FALSE(policy.retain_selection);
  EXPECT_FALSE(policy.publish_ok);
}

TEST(VideoDomProbeLogic, ObjectChurnDoesNotBlockProvisionalPromotion) {
  const auto events = probe::machine_event_policy(
    {.foreground = 5, .object = 10},
    {.foreground = 5, .object = 11}
  );
  const auto policy = probe::cached_refresh_policy(
    probe::cached_selection_phase_e::provisional,
    true,
    events
  );

  EXPECT_TRUE(policy.retain_selection);
  EXPECT_EQ(policy.next_phase, probe::cached_selection_phase_e::established);
  EXPECT_TRUE(policy.publish_ok);
  EXPECT_TRUE(policy.request_follow_up_audit);
}

TEST(VideoDomProbeLogic, ForegroundChangeOrAbaVetoesOtherwiseExactCachedRefresh) {
  for (const auto phase : {probe::cached_selection_phase_e::provisional, probe::cached_selection_phase_e::established}) {
    for (const auto after_foreground : {6u, 7u}) {
      // A->B and A->B->A both revoke authority even when retained objects, root and geometry
      // match after a successful COM refresh. The latter must not publish on the fast tick.
      const auto events = probe::machine_event_policy(
        {.foreground = 5, .object = 10},
        {.foreground = after_foreground, .object = 10}
      );
      const auto policy = probe::cached_refresh_policy(phase, true, events);
      EXPECT_TRUE(events.invalidate_semantic_state);
      EXPECT_FALSE(policy.retain_selection);
      EXPECT_FALSE(policy.publish_ok);
      EXPECT_TRUE(policy.request_follow_up_audit);
    }
  }
}

TEST(VideoDomProbeLogic, EstablishedSelectionStaysEstablishedAfterExactRefresh) {
  const auto policy = probe::cached_refresh_policy(
    probe::cached_selection_phase_e::established,
    true,
    {}
  );

  EXPECT_TRUE(policy.retain_selection);
  EXPECT_EQ(policy.next_phase, probe::cached_selection_phase_e::established);
  EXPECT_TRUE(policy.publish_ok);
}

TEST(VideoDomProbeLogic, LongCensusRetainsProgressWhileServicingFreshHeartbeats) {
  using namespace std::chrono_literals;
  std::chrono::steady_clock::duration elapsed {};
  std::chrono::steady_clock::duration last_service {};
  std::chrono::steady_clock::duration last_heartbeat {};
  std::size_t checkpoints = 0;
  // This complete walk takes ten seconds. Restarting at the former two-second budget
  // would never reach its final candidate; a service checkpoint must preserve its progress.
  for (std::size_t visited = 0; visited < 5000; ++visited) {
    elapsed += 2ms;
    const auto action = probe::census_checkpoint_policy(
      elapsed, elapsed - last_service, visited, 20000, 15s, 100ms
    );
    ASSERT_NE(action, probe::census_checkpoint_e::exhausted);
    if (action == probe::census_checkpoint_e::service) {
      ++checkpoints;
      last_service = elapsed;
      if (elapsed - last_heartbeat >= 1s) {
        last_heartbeat = elapsed;
      }
    }
    EXPECT_LT(elapsed - last_heartbeat, 2500ms);
  }
  EXPECT_EQ(elapsed, 10s);
  EXPECT_EQ(checkpoints, 100u);
  EXPECT_EQ(last_heartbeat, elapsed);
  // Completion still stages only an unpublished selection. Servicing was not authority.
  const auto census = probe::complete_census_policy(
    {.index = 0, .reason = probe::selection_reason_e::single}, false
  );
  EXPECT_TRUE(census.stage_selection);
  EXPECT_FALSE(census.publish_ok);
  EXPECT_FALSE(probe::cached_refresh_policy(census.phase, false, {}).publish_ok);
  EXPECT_TRUE(probe::cached_refresh_policy(census.phase, true, {}).publish_ok);
}

TEST(VideoDomProbeLogic, CensusLifetimeAndNodeLimitsTakePrecedenceOverService) {
  using namespace std::chrono_literals;
  EXPECT_EQ(probe::census_checkpoint_policy(99ms, 99ms, 99, 20000, 15s, 100ms),
    probe::census_checkpoint_e::continue_walk);
  EXPECT_EQ(probe::census_checkpoint_policy(100ms, 100ms, 100, 20000, 15s, 100ms),
    probe::census_checkpoint_e::service);
  EXPECT_EQ(probe::census_checkpoint_policy(14999ms, 99ms, 19999, 20000, 15s, 100ms),
    probe::census_checkpoint_e::continue_walk);
  EXPECT_EQ(probe::census_checkpoint_policy(15s, 100ms, 1000, 20000, 15s, 100ms),
    probe::census_checkpoint_e::exhausted);
  EXPECT_EQ(probe::census_checkpoint_policy(1s, 100ms, 20000, 20000, 15s, 100ms),
    probe::census_checkpoint_e::exhausted);
}

// A player's clock is a new node every second: the walk reads its parent's children again and
// does not fail. A node that keeps failing uses the bounds up and is the error it was before.
TEST(VideoDomProbeLogic, AVanishedNodeIsReadAgainFromItsParentWithinBounds) {
  EXPECT_TRUE(probe::vanished_node_rewalk_allowed(0u, 0u));
  EXPECT_TRUE(probe::vanished_node_rewalk_allowed(probe::maximum_vanished_rewalks_per_parent - 1u, 0u));
  EXPECT_FALSE(probe::vanished_node_rewalk_allowed(probe::maximum_vanished_rewalks_per_parent, 0u));
  EXPECT_TRUE(probe::vanished_node_rewalk_allowed(0u, probe::maximum_vanished_rewalks_per_census - 1u));
  EXPECT_FALSE(probe::vanished_node_rewalk_allowed(0u, probe::maximum_vanished_rewalks_per_census));
}

// The video selected before a census is set aside when it changes while the census runs. Once
// that census stages another video, the one set aside is not staged again from memory.
TEST(VideoDomProbeLogic, ACensusThatChoosesAnotherVideoForgetsTheOneSetAside) {
  EXPECT_TRUE(probe::remembered_selection_survives_census(-7, -20, -7, -20));
  EXPECT_FALSE(probe::remembered_selection_survives_census(-7, -20, -7, -21));
  EXPECT_FALSE(probe::remembered_selection_survives_census(-7, -20, -8, -20));
}

// The first children of a list whose reading failed part-way stay queued under the lineage that
// is then taken as gone. They are not visited from there: the list is read again and lists them.
TEST(VideoDomProbeLogic, AQueuedNodeUnderAGoneLineageIsNotVisited) {
  struct lineage_t {
    std::shared_ptr<lineage_t> parent;
    bool gone {};
  };

  const auto top = std::make_shared<lineage_t>();
  const auto middle = std::make_shared<lineage_t>(top);
  const auto bottom = std::make_shared<lineage_t>(middle);
  EXPECT_FALSE(probe::under_gone_lineage(std::shared_ptr<lineage_t> {}));
  EXPECT_FALSE(probe::under_gone_lineage(bottom));
  top->gone = true;
  EXPECT_TRUE(probe::under_gone_lineage(bottom));
  EXPECT_TRUE(probe::under_gone_lineage(top));
  top->gone = false;
  bottom->gone = true;
  EXPECT_TRUE(probe::under_gone_lineage(bottom));
  EXPECT_FALSE(probe::under_gone_lineage(middle));
}

// The player's clock: its text node is listed, replaced, and fails when the walk reaches it.
TEST(VideoDomProbeLogic, AFailedNodeHasItsParentReadAgainOncePerReading) {
  using enum probe::vanished_node_e;
  const probe::vanished_node_t clock {.has_parent = true};
  EXPECT_EQ(probe::vanished_node_policy(clock), read_parent_again);

  // The rest of a part of the page torn down at once: the reading is queued, or was made.
  auto sibling = clock;
  sibling.reread_pending = true;
  EXPECT_EQ(probe::vanished_node_policy(sibling), drop);
  auto listed_earlier = clock;
  listed_earlier.older_reading = true;
  EXPECT_EQ(probe::vanished_node_policy(listed_earlier), drop);
  // Nodes queued under a node that was itself taken as gone, at any bound.
  probe::vanished_node_t orphan {.has_parent = true, .under_gone_ancestor = true};
  orphan.parent_rewalks = probe::maximum_vanished_rewalks_per_parent;
  orphan.census_rewalks = probe::maximum_vanished_rewalks_per_census;
  EXPECT_EQ(probe::vanished_node_policy(orphan), drop);

  // A node its parent still lists and that still answers nothing uses the bounds up: the census
  // is incomplete, as it was for every failed node before.
  auto stubborn = clock;
  stubborn.parent_rewalks = probe::maximum_vanished_rewalks_per_parent;
  EXPECT_EQ(probe::vanished_node_policy(stubborn), error);
  auto busy_page = clock;
  busy_page.census_rewalks = probe::maximum_vanished_rewalks_per_census;
  EXPECT_EQ(probe::vanished_node_policy(busy_page), error);
  // The root has no parent to read again.
  EXPECT_EQ(probe::vanished_node_policy({}), error);
}

TEST(VideoDomProbeLogic, BusyDocumentCanSettleBeforeTheLastRereadOnlyOncePerCensus) {
  using enum probe::vanished_node_e;
  using namespace std::chrono_literals;
  probe::vanished_node_t node {.has_parent = true};
  for (; node.parent_rewalks + 1 < probe::maximum_vanished_rewalks_per_parent; ++node.parent_rewalks) {
    EXPECT_EQ(probe::vanished_node_policy(node), read_parent_again);
  }
  EXPECT_EQ(probe::vanished_node_policy(node), settle_then_read_parent);
  EXPECT_EQ(probe::parent_settle_delay, 50ms);

  node.settle_used = true;
  ++node.parent_rewalks;
  EXPECT_EQ(probe::vanished_node_policy(node), error);
  // A different parent in this scan can still use its fourth read, without another wait.
  --node.parent_rewalks;
  EXPECT_EQ(probe::vanished_node_policy(node), read_parent_again);
  node.settle_used = false;
  node.census_rewalks = probe::maximum_vanished_rewalks_per_census;
  EXPECT_EQ(probe::vanished_node_policy(node), error);
}

TEST(VideoDomProbeLogic, FailedParentRereadCannotHideAnUnverifiedSubtreeBehindVisitedIdentity) {
  using enum probe::vanished_node_e;
  probe::vanished_node_t node {.has_parent = true, .reread_failed = true};
  EXPECT_EQ(probe::vanished_node_policy(node), error);
  node.reread_pending = true;
  EXPECT_EQ(probe::vanished_node_policy(node), error);
  node.under_gone_ancestor = true;
  EXPECT_EQ(probe::vanished_node_policy(node), drop);
}

// A page whose geometry never rests fails the refresh of every selection staged again: the helper
// must come back to a census and not stage the same objects again for ever.
TEST(VideoDomProbeLogic, ASelectionThatKeepsFailingItsRefreshIsNotRememberedForEver) {
  EXPECT_FALSE(probe::selection_worth_remembering(false, 0u)) << "never established: nothing to remember";
  EXPECT_TRUE(probe::selection_worth_remembering(true, 0u));
  EXPECT_TRUE(probe::selection_worth_remembering(true, probe::maximum_restages_without_establishing - 1u));
  EXPECT_FALSE(probe::selection_worth_remembering(true, probe::maximum_restages_without_establishing));
}

// Only another element rectangle of the same authenticated video counts as a moved video.
TEST(VideoDomProbeLogic, AuthenticatedRefreshTellsAMovedVideoFromOtherGeometryFailures) {
  using enum probe::cached_refresh_e;
  constexpr probe::rect_t video {200, 150, 1480, 870};
  constexpr probe::rect_t scrolled {200, 18, 1480, 738};
  const auto windowed = [&](const probe::rect_t &document, const probe::rect_t &now_video) {
    return probe::authenticated_refresh_outcome(
      probe::windowed_cache_refresh_matches(video, video, browser, document, now_video), video, now_video
    );
  };
  EXPECT_EQ(windowed(browser, video), matches);
  EXPECT_EQ(windowed(browser, scrolled), moved);
  // The rectangle is the one it was and only the document shows less of it: not a moved video.
  EXPECT_EQ(windowed({0, 200, 1920, 1080}, video), lost);
  // A fullscreen video that no longer covers the client reports another rectangle.
  constexpr probe::rect_t shrunk {100, 100, 1820, 980};
  EXPECT_EQ(
    probe::authenticated_refresh_outcome(
      probe::fullscreen_cache_refresh_matches(42, 42, browser, browser, shrunk), browser, shrunk
    ),
    moved
  );
}

// The page moved the player: the new geometry is staged in the tick that drops the old one, and
// the next tick publishes it when it reads the same geometry again.
TEST(VideoDomProbeLogic, AMovedVideoIsStagedAgainInTheFailingTickAndPublishedOnTheNextSameReading) {
  constexpr probe::rect_t old_video {73, 209, 1192, 838};
  constexpr probe::rect_t new_video {177, 209, 1715, 1069};
  const auto refreshed = probe::authenticated_refresh_outcome(
    probe::windowed_cache_refresh_matches(old_video, old_video, browser, browser, new_video), old_video, new_video
  );
  ASSERT_EQ(refreshed, probe::cached_refresh_e::moved);
  const auto dropped = probe::cached_refresh_policy(
    probe::cached_selection_phase_e::established, refreshed == probe::cached_refresh_e::matches, {}
  );
  // The failing tick publishes nothing positive: the old selection is dropped as before.
  EXPECT_FALSE(dropped.retain_selection);
  EXPECT_FALSE(dropped.publish_ok);
  EXPECT_TRUE(probe::restage_in_failing_tick(refreshed, {}, true, 0u));

  // Staged again from the same objects, as a census stages it: provisional and unpublished.
  const std::array candidates {candidate(-654267, new_video)};
  const auto selection = probe::select_authority_candidate(candidates, browser);
  ASSERT_TRUE(probe::selection_can_stage_provisional(selection));
  const auto authority = probe::selection_authority_rect(candidates, selection, browser);
  ASSERT_TRUE(authority);

  // One tick later the same reading confirms it.
  const auto confirmed = probe::cached_refresh_policy(
    probe::cached_selection_phase_e::provisional,
    probe::windowed_cache_refresh_matches(new_video, *authority, browser, browser, new_video),
    {}
  );
  EXPECT_TRUE(confirmed.retain_selection);
  EXPECT_EQ(confirmed.next_phase, probe::cached_selection_phase_e::established);
  EXPECT_TRUE(confirmed.publish_ok);
}

// A rectangle read once is never published: a video still moving on the next tick is staged
// again, and after the bound of restages the census takes over.
TEST(VideoDomProbeLogic, ASecondDifferentRectangleOnTheNextTickDoesNotPublish) {
  constexpr probe::rect_t staged_video {177, 209, 1715, 1069};
  constexpr probe::rect_t next_video {177, 77, 1715, 937};
  const auto refreshed = probe::authenticated_refresh_outcome(
    probe::windowed_cache_refresh_matches(staged_video, staged_video, browser, browser, next_video),
    staged_video,
    next_video
  );
  EXPECT_EQ(refreshed, probe::cached_refresh_e::moved);
  const auto policy = probe::cached_refresh_policy(
    probe::cached_selection_phase_e::provisional, refreshed == probe::cached_refresh_e::matches, {}
  );
  EXPECT_FALSE(policy.retain_selection);
  EXPECT_FALSE(policy.publish_ok);
  EXPECT_TRUE(probe::restage_in_failing_tick(refreshed, {}, true, 1u));
  EXPECT_FALSE(probe::restage_in_failing_tick(refreshed, {}, true, probe::maximum_restages_without_establishing));
}

// Everything but a moved video keeps the old path: `changed` now, the remembered objects or the
// census on a later tick.
TEST(VideoDomProbeLogic, OnlyAMovedRememberedVideoIsStagedAgainInTheFailingTick) {
  using enum probe::cached_refresh_e;
  // An object that does not authenticate, or other geometry than the video's rectangle.
  EXPECT_FALSE(probe::restage_in_failing_tick(lost, {}, true, 0u));
  // A refresh that matched has nothing to stage again.
  EXPECT_FALSE(probe::restage_in_failing_tick(matches, {}, true, 0u));
  // A foreground change is a hard veto, also for a video that only moved.
  const auto foreground_changed = probe::machine_event_policy(
    {.foreground = 5, .object = 10},
    {.foreground = 6, .object = 10}
  );
  EXPECT_FALSE(probe::restage_in_failing_tick(moved, foreground_changed, true, 0u));
  // Object churn on the page is advisory and does not hold it back.
  const auto object_churn = probe::machine_event_policy(
    {.foreground = 5, .object = 10},
    {.foreground = 5, .object = 11}
  );
  EXPECT_TRUE(probe::restage_in_failing_tick(moved, object_churn, true, 0u));
  // A selection that was never established is not remembered, so there is nothing to stage.
  EXPECT_FALSE(probe::restage_in_failing_tick(moved, {}, false, 0u));
}

TEST(VideoDomProbeLogic, ForegroundAbaDuringLongCensusCannotRefreshOrPublishAuthority) {
  using namespace std::chrono_literals;
  ASSERT_EQ(probe::census_checkpoint_policy(3s, 100ms, 1500, 20000, 15s, 100ms),
    probe::census_checkpoint_e::service);
  // The root may have returned to the same HWND/client. The pumped foreground-event
  // generation still proves the intervening authority loss and vetoes the unfinished walk.
  const auto events = probe::machine_event_policy(
    {.foreground = 5, .object = 10}, {.foreground = 7, .object = 12}
  );
  EXPECT_TRUE(events.discard_completed_scan);
  EXPECT_TRUE(events.invalidate_semantic_state);
  for (const auto phase : {probe::cached_selection_phase_e::provisional,
                          probe::cached_selection_phase_e::established}) {
    const auto refreshed = probe::cached_refresh_policy(phase, true, events);
    EXPECT_FALSE(refreshed.retain_selection);
    EXPECT_FALSE(refreshed.publish_ok);
  }
}

TEST(VideoDomProbeLogic, SamePagePlayerCanRecoverAtACheckpointBeforeTheCensusEnds) {
  using namespace std::chrono_literals;
  using retry = probe::player_retry_t;
  const retry::clock::time_point start {};
  retry player {7, start};
  // The first retry still finds the player unavailable. A later checkpoint
  // sees the same document and video at a new, stable location.
  ASSERT_TRUE(player.begin(7, start + 20ms));
  ASSERT_TRUE(player.begin(7, start + 120ms));
  constexpr probe::rect_t moved {80, 150, 1190, 775};
  constexpr probe::rect_t moving {80, 152, 1190, 777};
  for (const auto &second_read : {moving, moved}) {
    bool authorized = false;
    ASSERT_TRUE(probe::service_census_checkpoint([&]() {
      const bool exact = probe::windowed_cache_refresh_matches(moved, moved, browser, browser, second_read);
      return probe::cached_refresh_policy(probe::cached_selection_phase_e::provisional, exact, {});
    }, [&]() {
      return player.current(7, start + 125ms);
    }, [&](const auto &record) {
      authorized = record.publish_ok;
    }));
    EXPECT_EQ(authorized, second_read == moved);
  }
  EXPECT_EQ(player.attempts, 2u);
}

TEST(VideoDomProbeLogic, SamePagePlayerCannotSurviveTabOrFocusChangeDuringRetry) {
  using namespace std::chrono_literals;
  using retry = probe::player_retry_t;
  const retry::clock::time_point start {};
  retry player {7, start};
  ASSERT_TRUE(player.begin(7, start + 20ms));
  bool published = false;
  EXPECT_FALSE(probe::service_census_checkpoint([]() {
    return probe::cached_refresh_policy(probe::cached_selection_phase_e::provisional, true, {});
  }, [&]() {
    // A -> B -> A before the COM call returns, even with identical bounds.
    return player.current(9, start + 22ms);
  }, [&](const auto &) {
    published = true;
  }));
  EXPECT_FALSE(published);
  EXPECT_FALSE(player.begin(9, start + 120ms));
  EXPECT_FALSE(retry {}.begin(0, start));
}

TEST(VideoDomProbeLogic, SamePageRetryHasBothTimeAndAttemptLimits) {
  using namespace std::chrono_literals;
  using retry = probe::player_retry_t;
  const retry::clock::time_point start {};
  retry slow {7, start};
  EXPECT_TRUE(slow.begin(7, start + 1999ms));
  EXPECT_FALSE(slow.current(7, start + 2s));
  EXPECT_FALSE(slow.begin(7, start + 2s));
  retry fast {7, start};
  for (unsigned i = 0; i < 20; ++i) {
    ASSERT_TRUE(fast.begin(7, start + i * 50ms));
  }
  EXPECT_FALSE(fast.begin(7, start + 1s));
}

TEST(VideoDomProbeLogic, CensusServiceRevalidatesAfterComRefreshBeforePublishing) {
  for (const bool foreground_aba : {false, true}) {
    const probe::machine_event_generations_t before {.foreground = 5, .object = 10};
    auto after = before;
    bool foreground_matches = true;
    bool refreshed = false;
    bool published = false;
    const bool serviced = probe::service_census_checkpoint([&]() {
      // Exact COM refresh succeeds, but a foreground transition or client change occurs
      // while it is executing. The tentative positive must not become a heartbeat.
      refreshed = true;
      if (foreground_aba) after.foreground += 2;
      else foreground_matches = false;
      return probe::cached_refresh_policy(probe::cached_selection_phase_e::established, true, {});
    }, [&]() {
      EXPECT_TRUE(refreshed);
      return foreground_matches && !probe::machine_event_policy(before, after).invalidate_semantic_state;
    }, [&](const auto &) {
      published = true;
    });
    EXPECT_TRUE(refreshed);
    EXPECT_FALSE(serviced);
    EXPECT_FALSE(published);
  }
}

TEST(VideoDomProbeLogic, CensusServicePublishesOnlyAfterSuccessfulValidation) {
  bool refreshed = false;
  bool validated = false;
  bool published = false;
  EXPECT_TRUE(probe::service_census_checkpoint([&]() {
    refreshed = true;
    return probe::cached_refresh_policy(probe::cached_selection_phase_e::established, true, {});
  }, [&]() {
    EXPECT_TRUE(refreshed);
    validated = true;
    return true;
  }, [&](const auto &record) {
    EXPECT_TRUE(validated);
    EXPECT_TRUE(record.publish_ok);
    published = true;
  }));
  EXPECT_TRUE(published);
}

TEST(VideoDomProbeLogic, ResizeReacquiresAuthorityOnlyAfterNewCensusAndExactRefresh) {
  constexpr probe::rect_t old_client {1449, 295, 3568, 2032};
  constexpr probe::rect_t old_video {1626, 704, 3367, 1680};
  constexpr probe::rect_t new_client {1922, 0, 3838, 2086};
  constexpr probe::rect_t new_document {1922, 100, 3838, 2086};
  constexpr probe::rect_t new_video {2000, 400, 3760, 1390};
  ASSERT_TRUE(probe::windowed_cache_refresh_matches(
    old_video, old_video, old_client, old_client, old_video
  ));

  const bool old_cache_matches = probe::windowed_cache_refresh_matches(
    old_video, old_video, new_client, new_document, new_video
  );
  const auto dropped = probe::cached_refresh_policy(
    probe::cached_selection_phase_e::established, old_cache_matches, {}
  );
  EXPECT_FALSE(dropped.retain_selection);
  EXPECT_FALSE(dropped.publish_ok);

  // The same semantic video can be selected again at its new position, but a complete
  // census alone must not publish the replacement geometry as established authority.
  const std::array candidates {candidate(-262467, new_video)};
  const auto selection = probe::select_authority_candidate(candidates, new_client);
  ASSERT_TRUE(selection.index);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::single);
  const auto authority = probe::selection_authority_rect(candidates, selection, new_client);
  ASSERT_TRUE(authority);
  EXPECT_EQ(*authority, new_video);
  const auto census = probe::complete_census_policy(selection, false);
  ASSERT_TRUE(census.stage_selection);
  EXPECT_FALSE(census.revoke_cached_selection);
  EXPECT_EQ(census.phase, probe::cached_selection_phase_e::provisional);
  EXPECT_FALSE(census.publish_ok);

  // A stale retained object still reporting the pre-resize rectangle cannot promote it.
  const auto stale = probe::cached_refresh_policy(
    census.phase,
    probe::windowed_cache_refresh_matches(new_video, *authority, new_client, new_document, old_video),
    {}
  );
  EXPECT_FALSE(stale.retain_selection);
  EXPECT_FALSE(stale.publish_ok);

  const auto repeated_census = probe::complete_census_policy(selection, false);
  ASSERT_TRUE(repeated_census.stage_selection);
  EXPECT_FALSE(repeated_census.publish_ok);
  const auto refreshed = probe::cached_refresh_policy(
    repeated_census.phase,
    probe::windowed_cache_refresh_matches(new_video, *authority, new_client, new_document, new_video),
    probe::machine_event_policy({.foreground = 5, .object = 10},
                                {.foreground = 5, .object = 11})
  );
  EXPECT_TRUE(refreshed.retain_selection);
  EXPECT_EQ(refreshed.next_phase, probe::cached_selection_phase_e::established);
  EXPECT_TRUE(refreshed.publish_ok);
  EXPECT_TRUE(refreshed.request_follow_up_audit);
}

TEST(VideoDomProbeLogic, UncachedIncompleteRetriesFastButAccessibilityBacksOff) {
  EXPECT_EQ(
    probe::uncached_scan_retry_delay(
      probe::uncached_scan_outcome_e::traversal_incomplete
    ),
    std::chrono::milliseconds {1000}
  );
  EXPECT_EQ(
    probe::uncached_scan_retry_delay(
      probe::uncached_scan_outcome_e::accessibility_unavailable
    ),
    std::chrono::milliseconds {15000}
  );
}

TEST(VideoDomProbeLogic, FirstUncachedProviderFailureGetsOnePromptRestart) {
  using enum probe::uncached_scan_outcome_e;
  using namespace std::chrono_literals;
  EXPECT_EQ(probe::uncached_scan_retry_delay(provider_failure, false), 100ms);
  EXPECT_EQ(probe::uncached_scan_retry_delay(provider_failure, true), 1s);
  EXPECT_EQ(probe::uncached_scan_retry_delay(traversal_incomplete, false), 1s);
  EXPECT_EQ(probe::uncached_scan_retry_delay(warming_up, false), 1s);
  EXPECT_EQ(probe::uncached_scan_retry_delay(accessibility_unavailable, false), 15s);
  EXPECT_EQ(probe::uncached_scan_retry_delay(accessibility_unavailable, true), 15s);
}

TEST(VideoDomProbeLogic, ScrollDuringOrAfterNegativeCensusGetsOnePromptAudit) {
  using namespace std::chrono_literals;
  const std::array documents {-40L, -41L};
  const auto churn = probe::machine_event_policy({7, 1}, {7, 3});
  ASSERT_FALSE(churn.discard_completed_scan);
  for (const auto reason : {probe::selection_reason_e::none, probe::selection_reason_e::clipped_strip}) {
    const auto lost = probe::census_schedule_t::after_negative(reason, -41, documents);
    EXPECT_EQ(lost.delay(churn.request_follow_up_audit), 200ms);
    EXPECT_EQ(lost.delay(false), 15s);
    EXPECT_EQ(lost.on_activity, 200ms);
    // The complete negative cleared last_published_document. Repeated DOM
    // activity on an empty page cannot keep triggering fast tree walks.
    const auto still_empty = probe::census_schedule_t::after_negative(reason, 0, documents);
    EXPECT_EQ(still_empty.delay(true), 3s);
    EXPECT_EQ(still_empty.delay(false), 15s);
  }
}

TEST(VideoDomProbeLogic, OrdinaryPagesAndOtherDocumentsKeepNormalAuditCadence) {
  using namespace std::chrono_literals;
  using enum probe::selection_reason_e;
  const std::array documents {-41L};
  EXPECT_EQ(probe::census_schedule_t {}.delay(true), 3s);
  EXPECT_EQ(probe::census_schedule_t::after_negative(none, -40, documents).delay(true), 3s);
  EXPECT_EQ(probe::census_schedule_t::after_negative(none, -41, {}).delay(true), 3s);
  EXPECT_EQ(probe::census_schedule_t::after_negative(ambiguous, -41, documents).delay(true), 3s);
}

TEST(VideoDomProbeLogic, RectangleMathHandlesPartialAndNegativeCoordinates) {
  constexpr probe::rect_t monitor {-1920, 0, 0, 1080};
  constexpr probe::rect_t partial {-2000, 100, -100, 900};
  const auto clipped = probe::rect_intersection(monitor, partial);
  ASSERT_TRUE(clipped);
  EXPECT_EQ(*clipped, (probe::rect_t {-1920, 100, -100, 900}));
  EXPECT_FALSE(probe::rect_contains(monitor, partial));
  EXPECT_EQ(probe::rect_area(*clipped), 1820ULL * 800ULL);
}

TEST(VideoDomProbeLogic, ClipsOnlyOnePixelOfEndpointRounding) {
  constexpr probe::rect_t outer {0, 0, 1920, 1080};
  const auto clipped = probe::clip_if_within_tolerance(
    outer,
    probe::rect_t {-1, 20, 1921, 1060}
  );
  ASSERT_TRUE(clipped);
  EXPECT_EQ(*clipped, (probe::rect_t {0, 20, 1920, 1060}));
  EXPECT_FALSE(probe::clip_if_within_tolerance(
    outer,
    probe::rect_t {-2, 20, 1920, 1060}
  ));
}

TEST(VideoDomProbeLogic, SelectsOneAvailableFullyContainedVideo) {
  const std::array candidates {
    candidate(1, {200, 100, 1720, 955}),
    candidate(2, {0, 0, 0, 0}, false, false),
  };
  const auto selection = probe::select_candidate(candidates, browser);
  ASSERT_TRUE(selection.index);
  EXPECT_EQ(*selection.index, 0U);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::single);
}

TEST(VideoDomProbeLogic, SelectsTheUniqueLargestVideo) {
  const std::array candidates {
    candidate(10, {200, 100, 1720, 955}),
    candidate(20, {1500, 50, 1850, 250}),
  };
  const auto selection = probe::select_candidate(candidates, browser);
  ASSERT_TRUE(selection.index);
  EXPECT_EQ(*selection.index, 0U);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::largest);
}

TEST(VideoDomProbeLogic, EqualLargestVideosRemainAmbiguous) {
  const std::array candidates {
    candidate(10, {100, 100, 900, 700}),
    candidate(20, {1000, 100, 1800, 700}),
  };
  const auto selection = probe::select_candidate(candidates, browser);
  EXPECT_FALSE(selection.index);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::ambiguous);
}

TEST(VideoDomProbeLogic, TinyVideoIsListedButNotSelected) {
  auto tiny = candidate(1, {10, 10, 20, 20});
  tiny.credible_size = false;
  const std::array candidates {tiny};
  const auto selection = probe::select_candidate(candidates, browser);
  EXPECT_FALSE(selection.index);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::none);
}

TEST(VideoDomProbeLogic, RejectsUnavailableOrFullyOccludedWindowedVideo) {
  const std::array candidates {
    candidate(1, {0, 0, 0, 0}, true, false),
    candidate(2, {200, 100, 1200, 900}, false, true),
  };
  const auto selection = probe::select_candidate(candidates, browser);
  EXPECT_FALSE(selection.index);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::none);
  EXPECT_TRUE(probe::rect_contains(browser, candidates[1].element_rect));
}

TEST(VideoDomProbeLogic, PartiallyClippedMainVideoCannotPromoteASmallerAd) {
  auto clipped_main = candidate(1, {-1300, 100, 200, 950}, true, false);
  clipped_main.visible_rect = {0, 100, 200, 950};
  const std::array candidates {
    clipped_main,
    candidate(2, {1000, 200, 1600, 550}),
  };
  const auto selection = probe::select_candidate(candidates, browser);
  ASSERT_TRUE(selection.index);
  EXPECT_EQ(*selection.index, 0u);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::largest);
  EXPECT_LT(probe::rect_area(clipped_main.visible_rect), probe::rect_area(candidates[1].visible_rect));
}

TEST(VideoDomProbeLogic, UnavailableVideoCannotAuthorizeOrPoisonAvailableVideo) {
  auto clipped_main = candidate(1, {-100, 100, 1400, 950}, false, false);
  clipped_main.visible_rect = {0, 100, 1400, 950};
  const std::array candidates {
    clipped_main,
    candidate(2, {1400, 100, 1800, 400}),
  };
  const auto selection = probe::select_candidate(candidates, browser);
  ASSERT_TRUE(selection.index);
  EXPECT_EQ(*selection.index, 1u);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::single);
}

TEST(VideoDomProbeLogic, BrowserWidthVideoPublishesItsExactDocumentClippedViewport) {
  constexpr probe::rect_t client {0, 0, 3840, 2088};
  constexpr probe::rect_t document {0, 132, 3840, 2088};
  constexpr probe::rect_t element {277, 85, 2813, 1512};
  constexpr probe::rect_t expected {277, 132, 2813, 1512};
  const auto visible = probe::windowed_video_viewport(client, document, element);
  ASSERT_TRUE(visible);
  EXPECT_EQ(*visible, expected);
  auto video = candidate(-764704, element, true, false);
  video.visible_rect = *visible;
  const std::array candidates {video};
  const auto selected = probe::select_authority_candidate(candidates, client);
  ASSERT_TRUE(selected.index);
  EXPECT_EQ(selected.reason, probe::selection_reason_e::single);
  EXPECT_EQ(probe::selection_authority_rect(candidates, selected, client), visible);
  EXPECT_TRUE(probe::windowed_cache_refresh_matches(element, expected, client, document, element));
  // The document may overscan the client without changing these exact visible video pixels.
  EXPECT_TRUE(probe::windowed_cache_refresh_matches(element, expected, client, {-500, 132, 4500, 2200}, element));
  EXPECT_FALSE(probe::windowed_cache_refresh_matches(element, expected, client, {0, 133, 3840, 2088}, element));
}

TEST(VideoDomProbeLogic, EqualFullElementAreasRemainAmbiguousWhenClippingDiffers) {
  auto first = candidate(1, {-100, 0, 1100, 900}, true, false);
  first.visible_rect = {0, 0, 1100, 900};
  auto second = candidate(2, {1000, 0, 2200, 900}, true, false);
  second.visible_rect = {1000, 0, 1920, 900};
  const std::array candidates {first, second};
  const auto selected = probe::select_authority_candidate(candidates, browser);
  EXPECT_FALSE(selected.index);
  EXPECT_EQ(selected.reason, probe::selection_reason_e::ambiguous);
}

TEST(VideoDomProbeLogic, TinyVisibleSliverDoesNotPromoteSmallerAdvert) {
  auto main = candidate(1, {-1900, 100, 20, 1000}, true, false);
  main.visible_rect = {0, 100, 20, 1000};
  const std::array candidates {main, candidate(2, {1000, 100, 1500, 500})};
  const auto selected = probe::select_authority_candidate(candidates, browser);
  EXPECT_FALSE(selected.index);
  EXPECT_EQ(selected.reason, probe::selection_reason_e::none);
  EXPECT_FALSE(probe::windowed_cache_refresh_matches(main.element_rect, main.visible_rect, browser, browser, main.element_rect));
}

TEST(VideoDomProbeLogic, ScrollingBelowFivePercentCannotPromoteAnotherFullCoverVideo) {
  // The same player wins by full element area on both sides of 5% (96 columns).
  for (const long columns : {97L, 96L, 95L}) {
    auto main = candidate(7, {columns - 2400, 0, columns, 1080}, true, false);
    main.visible_rect = {0, 0, columns, 1080};
    const auto clone = candidate(2, browser);
    for (const auto &videos : {std::array {main, clone}, std::array {clone, main}}) {
      SCOPED_TRACE(columns);
      EXPECT_FALSE(probe::select_authority_candidate(videos, browser).index);
      const auto fullscreen = probe::select_authority_candidate(videos, browser, 1, true);
      ASSERT_TRUE(fullscreen.index);
      EXPECT_EQ(videos[*fullscreen.index].unique_id, 2);
      EXPECT_EQ(fullscreen.reason, probe::selection_reason_e::fullscreen);
    }
  }
}

TEST(VideoDomProbeLogic, ScrolledVideoStripsDoNotBecomeNewScenesOrPromoteAnAdvert) {
  constexpr probe::rect_t client {0, 0, 3840, 2088};
  constexpr probe::rect_t document {0, 132, 3840, 2088};
  // Two scrolled players from the XR session, plus horizontal scrolling.
  for (const auto element : std::array {
         probe::rect_t {818, -730, 3000, 495},
         probe::rect_t {818, -400, 2451, 519},
         probe::rect_t {-600, 132, 340, 1872},
       }) {
    auto video = candidate(1, element, true, false);
    const auto visible = probe::windowed_video_viewport(client, document, element);
    ASSERT_TRUE(visible);
    ASSERT_TRUE(probe::credible_video_extent(*visible, client));
    video.visible_rect = *visible;
    const std::array candidates {video, candidate(2, {3100, 900, 3800, 1500})};
    const auto ranked = probe::select_candidate(candidates, client);
    ASSERT_EQ(ranked.index, 0u);
    const auto selection = probe::select_authority_candidate(candidates, client);
    EXPECT_FALSE(selection.index);
    EXPECT_EQ(selection.reason, probe::selection_reason_e::clipped_strip);
    EXPECT_FALSE(probe::selection_can_stage_provisional(selection));
    EXPECT_FALSE(probe::selection_authority_rect(candidates, ranked, client));
    EXPECT_FALSE(probe::windowed_cache_refresh_matches(element, *visible, client, document, element));
  }
}

TEST(VideoDomProbeLogic, NativePanoramaAndMeaningfulClippingRemainEligible) {
  constexpr probe::rect_t visible {0, 0, 1600, 400};
  for (const auto element : std::array {visible, probe::rect_t {0, -400, 1600, 400}}) {
    auto video = candidate(1, element);
    video.visible_rect = visible;
    const std::array candidates {video};
    const auto selection = probe::select_authority_candidate(candidates, browser);
    EXPECT_EQ(probe::selection_authority_rect(candidates, selection, browser), visible);
    EXPECT_TRUE(probe::windowed_cache_refresh_matches(element, visible, browser, browser, element));
  }
  EXPECT_FALSE(probe::clipped_video_strip({0, -600, 1600, 400}, {0, 0, 1600, 400}));
  EXPECT_TRUE(probe::clipped_video_strip({0, -600, 1601, 400}, {0, 0, 1601, 400}));
  EXPECT_FALSE(probe::clipped_video_strip({-600, 0, 400, 1600}, {0, 0, 400, 1600}));
  EXPECT_TRUE(probe::clipped_video_strip({-600, 0, 400, 1601}, {0, 0, 400, 1601}));
  auto full = candidate(1, browser);
  full.visible_rect = {0, 0, 1601, 400};
  const std::array candidates {full};
  EXPECT_FALSE(probe::select_authority_candidate(candidates, browser).index);
  EXPECT_EQ(probe::select_authority_candidate(candidates, browser, 1, true).reason, probe::selection_reason_e::fullscreen);
}

TEST(VideoDomProbeLogic, VisibleViewportMustMeetExistingFivePercentThreshold) {
  constexpr probe::rect_t client {0, 0, 1000, 1000};
  EXPECT_TRUE(probe::credible_video_extent({0, 0, 1000, 50}, client));
  EXPECT_FALSE(probe::credible_video_extent({0, 0, 1000, 49}, client));
  constexpr probe::rect_t odd_client {0, 0, 1001, 1001};
  EXPECT_FALSE(probe::credible_video_extent({0, 0, 334, 150}, odd_client));  // 50,100 < 50,100.05
  EXPECT_TRUE(probe::credible_video_extent({0, 0, 335, 150}, odd_client));
  EXPECT_FALSE(probe::windowed_video_viewport(client, {0, 0, 0, 1000}, client));
  EXPECT_FALSE(probe::windowed_video_viewport(client, client, {1200, 0, 1500, 1000}));
}

TEST(VideoDomProbeLogic, FullMonitorClientHintRequiresExactValidPhysicalBounds) {
  constexpr probe::rect_t monitor {-1920, 0, 0, 1080};
  EXPECT_TRUE(probe::client_fills_monitor(monitor, monitor));
  EXPECT_FALSE(probe::client_fills_monitor({-1920, 0, 0, 1040}, monitor));
  EXPECT_FALSE(probe::client_fills_monitor({-1919, 0, 0, 1080}, monitor));
  EXPECT_FALSE(probe::client_fills_monitor({0, 0, 0, 0}, {0, 0, 0, 0}));
}

TEST(VideoDomProbeLogic, DuplicateFullClientVideosAuthorizeFullscreen) {
  const std::array candidates {
    candidate(20, {0, 0, 1920, 1080}),
    candidate(10, {0, 0, 1920, 1080}),
  };

  for (const bool full_monitor_client : {false, true}) {
    const auto selection = probe::select_authority_candidate(candidates, browser, 1, full_monitor_client);
    ASSERT_TRUE(selection.index);
    EXPECT_EQ(*selection.index, 1U);
    EXPECT_EQ(selection.reason, probe::selection_reason_e::fullscreen);
    EXPECT_EQ(
      probe::selection_authority_rect(candidates, selection, browser),
      std::optional<probe::rect_t> {browser}
    );
  }
}

TEST(VideoDomProbeLogic, UniqueFullClientVideoKeepsWindowedAuthorityAtAnyScreenPosition) {
  // Full-client coverage does not prove that the browser itself fills the captured output.
  for (const auto client : {browser, probe::rect_t {200, 100, 1600, 900}}) {
    const std::array candidates {candidate(7, client)};
    const auto selection = probe::select_authority_candidate(candidates, client);
    ASSERT_TRUE(selection.index);
    EXPECT_EQ(selection.reason, probe::selection_reason_e::single);
    const auto authority = probe::selection_authority_rect(candidates, selection, client);
    ASSERT_TRUE(authority);
    EXPECT_EQ(*authority, client);
    EXPECT_TRUE(probe::windowed_cache_refresh_matches(client, *authority, client, client, client));
    const auto census = probe::complete_census_policy(selection, false);
    EXPECT_FALSE(census.publish_ok);
    EXPECT_TRUE(probe::cached_refresh_policy(census.phase, true, {}).publish_ok);
  }
}

TEST(VideoDomProbeLogic, FullCoverVideoPrefersItsVerifiedDocumentClippedWindowedViewport) {
  auto clipped = candidate(7, {-30, -20, 1950, 1100}, true, false);
  clipped.visible_rect = {100, 80, 1820, 1000};
  const std::array candidates {clipped};
  const auto selection = probe::select_authority_candidate(candidates, browser);
  ASSERT_TRUE(selection.index);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::single);
  EXPECT_EQ(probe::selection_authority_rect(candidates, selection, browser), std::optional<probe::rect_t> {clipped.visible_rect});
}

TEST(VideoDomProbeLogic, FullMonitorClientPreservesRelaxedUniqueVideoRefresh) {
  constexpr probe::rect_t monitor {-1920, 0, 0, 1080};
  const bool full_monitor_client = probe::client_fills_monitor(monitor, monitor);
  const std::array candidates {candidate(7, monitor)};
  const auto selection = probe::select_authority_candidate(candidates, monitor, 1, full_monitor_client);
  ASSERT_TRUE(selection.index);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::fullscreen);
  const auto authority = probe::selection_authority_rect(candidates, selection, monitor);
  ASSERT_TRUE(authority);
  EXPECT_EQ(*authority, monitor);
  // Harmless element overscan and document clipping would revoke strict windowed refresh,
  // but they do not revoke the established full-monitor client/video authority.
  constexpr probe::rect_t new_video {-1950, -20, 30, 1100};
  constexpr probe::rect_t new_document {-1920, 100, 0, 1000};
  EXPECT_FALSE(probe::windowed_cache_refresh_matches(monitor, *authority, monitor, new_document, new_video));
  EXPECT_TRUE(probe::fullscreen_cache_refresh_matches(7, 7, *authority, monitor, new_video));
}

TEST(VideoDomProbeLogic, FullClientSelectionIsIndependentOfTraversalOrder) {
  const std::array forward {
    candidate(30, {0, 0, 1920, 1080}),
    candidate(10, {-20, -10, 1940, 1090}, true, false),
  };
  const std::array reverse {forward[1], forward[0]};

  const auto forward_selection = probe::select_authority_candidate(forward, browser);
  const auto reverse_selection = probe::select_authority_candidate(reverse, browser);
  ASSERT_TRUE(forward_selection.index);
  ASSERT_TRUE(reverse_selection.index);
  EXPECT_EQ(forward[*forward_selection.index].unique_id, 10);
  EXPECT_EQ(reverse[*reverse_selection.index].unique_id, 10);
  EXPECT_EQ(forward_selection.reason, probe::selection_reason_e::fullscreen);
  EXPECT_EQ(reverse_selection.reason, probe::selection_reason_e::fullscreen);
  EXPECT_EQ(
    probe::selection_authority_rect(forward, forward_selection, browser),
    probe::selection_authority_rect(reverse, reverse_selection, browser)
  );
}

TEST(VideoDomProbeLogic, FullClientVideoBeatsUnrelatedPartialCandidate) {
  auto partial = candidate(1, {-100, 100, 1400, 950}, true, false);
  partial.visible_rect = {0, 100, 1400, 950};
  const std::array candidates {
    partial,
    candidate(2, {0, 0, 1920, 1080}),
  };

  const auto selection = probe::select_authority_candidate(candidates, browser);
  ASSERT_TRUE(selection.index);
  EXPECT_EQ(*selection.index, 1U);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::largest);
}

TEST(VideoDomProbeLogic, FullClientFallbackRetainsItsIndependentDocumentClippingPolicy) {
  auto document_clipped = candidate(7, {-30, -20, 1950, 1100}, true, false);
  document_clipped.visible_rect = {0, 0, 1920, 20};
  document_clipped.fullscreen_available =
    probe::fullscreen_semantic_available(true, true, true);
  const std::array candidates {document_clipped};

  EXPECT_FALSE(probe::select_candidate(candidates, browser).index);
  const auto selection = probe::select_authority_candidate(candidates, browser);
  ASSERT_TRUE(selection.index);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::fullscreen);
  EXPECT_EQ(
    probe::selection_authority_rect(candidates, selection, browser),
    std::optional<probe::rect_t> {browser}
  );
}

TEST(VideoDomProbeLogic, UnavailableDocumentCannotAuthorizeFullClientVideo) {
  auto unavailable_document = candidate(7, {0, 0, 1920, 1080}, false, true);
  // The element itself may be geometrically full-client, but census collection leaves this false
  // when its owning document has an unavailable IA2 state.
  unavailable_document.fullscreen_available =
    probe::fullscreen_semantic_available(true, true, false);
  const std::array candidates {unavailable_document};

  const auto selection = probe::select_authority_candidate(candidates, browser);
  EXPECT_FALSE(selection.index);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::none);
}

TEST(VideoDomProbeLogic, UnavailableVideoCannotAuthorizeFullClientVideo) {
  auto unavailable_video = candidate(8, {0, 0, 1920, 1080}, false, true);
  unavailable_video.fullscreen_available =
    probe::fullscreen_semantic_available(false, true, true);
  const std::array candidates {unavailable_video};

  const auto selection = probe::select_authority_candidate(candidates, browser);
  EXPECT_FALSE(selection.index);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::none);
}

TEST(VideoDomProbeLogic, MaximizedBrowserDoesNotPromoteNonCoveringPageVideo) {
  const std::array candidates {
    candidate(9, {0, 120, 1920, 1080}),
  };

  const auto selection = probe::select_authority_candidate(candidates, browser);
  ASSERT_TRUE(selection.index);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::single);
  const std::optional<probe::rect_t> expected {
    probe::rect_t {0, 120, 1920, 1080}
  };
  EXPECT_EQ(
    probe::selection_authority_rect(candidates, selection, browser),
    expected
  );
}

TEST(VideoDomProbeLogic, EqualWindowedRoiCandidatesRemainAmbiguous) {
  const std::array candidates {
    candidate(10, {100, 100, 900, 700}),
    candidate(20, {1000, 100, 1800, 700}),
  };

  const auto selection = probe::select_authority_candidate(candidates, browser);
  EXPECT_FALSE(selection.index);
  EXPECT_EQ(selection.reason, probe::selection_reason_e::ambiguous);
}

TEST(VideoDomProbeLogic, CompleteFullscreenCensusCanStageAuthority) {
  const probe::selection_t selection {
    .index = 0,
    .reason = probe::selection_reason_e::fullscreen,
  };

  const auto policy = probe::complete_census_policy(selection, false);
  EXPECT_TRUE(policy.stage_selection);
  EXPECT_FALSE(policy.revoke_cached_selection);
  EXPECT_EQ(policy.phase, probe::cached_selection_phase_e::provisional);
  EXPECT_FALSE(policy.publish_ok);
}

TEST(VideoDomProbeLogic, WindowedCacheRefreshKeepsStableVideoThroughDocumentLayoutChanges) {
  constexpr probe::rect_t video {200, 150, 1480, 870};
  EXPECT_TRUE(probe::windowed_cache_refresh_matches(video, video, browser, browser, video));
  // A document header/footer can move while the same video retains its exact screen authority.
  EXPECT_TRUE(probe::windowed_cache_refresh_matches(
    video, video, browser, {0, 40, 1920, 1040}, video
  ));
  EXPECT_TRUE(probe::windowed_cache_refresh_matches(video, video, browser, {20, 0, 1900, 1080}, video));
}

TEST(VideoDomProbeLogic, WindowedCacheRefreshRejectsVideoMotionOrVisibleViewportChanges) {
  constexpr probe::rect_t video {200, 150, 1480, 870};
  EXPECT_FALSE(probe::windowed_cache_refresh_matches(video, video, browser, browser, {201, 150, 1481, 870}));
  EXPECT_FALSE(probe::windowed_cache_refresh_matches(video, video, browser, {0, 151, 1920, 1080}, video));
  EXPECT_FALSE(probe::windowed_cache_refresh_matches(video, video, browser, {0, 152, 1920, 1080}, video));
  EXPECT_TRUE(probe::windowed_cache_refresh_matches(video, video, browser, {-2, 0, 1920, 1080}, video));
  EXPECT_FALSE(probe::windowed_cache_refresh_matches(video, video, browser, {0, 0, 0, 1080}, video));
  constexpr probe::rect_t tiny {200, 150, 210, 160};
  EXPECT_FALSE(probe::windowed_cache_refresh_matches(tiny, tiny, browser, browser, tiny));
}

TEST(VideoDomProbeLogic, WindowedCacheRefreshRequiresExactVisibleIntersection) {
  constexpr probe::rect_t edge_video {-1, 100, 1000, 800};
  constexpr probe::rect_t visible {0, 100, 1000, 800};
  EXPECT_TRUE(probe::windowed_cache_refresh_matches(edge_video, visible, browser, browser, edge_video));
  EXPECT_FALSE(probe::windowed_cache_refresh_matches(edge_video, edge_video, browser, browser, edge_video));
  EXPECT_FALSE(probe::windowed_cache_refresh_matches(edge_video, visible, browser, {1, 0, 1920, 1080}, edge_video));
}

TEST(VideoDomProbeLogic, FullscreenCacheRefreshAllowsDocumentAndOverscanChanges) {
  // Document geometry is intentionally absent from this policy. Only the retained video
  // identity, stable client authority, and continued full-client coverage are relevant.
  EXPECT_TRUE(probe::fullscreen_cache_refresh_matches(
    42,
    42,
    browser,
    browser,
    {-40, -25, 1960, 1110}
  ));
  EXPECT_TRUE(probe::fullscreen_cache_refresh_matches(
    42,
    42,
    browser,
    browser,
    {0, 0, 1920, 1080}
  ));
}

TEST(VideoDomProbeLogic, FullscreenCacheRefreshRejectsIdentityOrAuthorityChange) {
  EXPECT_FALSE(probe::fullscreen_cache_refresh_matches(
    42,
    43,
    browser,
    browser,
    {0, 0, 1920, 1080}
  ));
  EXPECT_FALSE(probe::fullscreen_cache_refresh_matches(
    42,
    42,
    browser,
    {10, 10, 1930, 1090},
    {0, 0, 1930, 1090}
  ));
  EXPECT_FALSE(probe::fullscreen_cache_refresh_matches(
    42,
    42,
    browser,
    browser,
    {2, 0, 1920, 1080}
  ));
}
