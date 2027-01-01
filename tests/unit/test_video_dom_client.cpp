/**
 * @file tests/unit/test_video_dom_client.cpp
 * @brief Host-side video-DOM protocol and coordinate mapping tests.
 */

#include "src/platform/windows/video_dom_client.h"

#include <chrono>
#include <gtest/gtest.h>
#include <limits>
#include <string>
#include <string_view>

namespace {
  using namespace std::chrono_literals;
  namespace video_dom = platf::video_dom;

  constexpr std::string_view ok_record =
    "SUNSHINE_VIDEO_DOM_V1\t1\tok\t4660\t991\t-200\t-19121\t29\t203\t1802\t1201";
  constexpr std::string_view ok_fullscreen_record =
    "SUNSHINE_VIDEO_DOM_V1\t2\tok-fullscreen\t4660\t991\t-200\t-19121\t0\t0\t1920\t1080";

  TEST(VideoDomClientProtocol, ParsesExactOkRecord) {
    const auto parsed = video_dom::detail::parse_protocol_record(ok_record);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->status, video_dom::status_e::ok);
    EXPECT_EQ(parsed->sequence, 1u);
    EXPECT_EQ(parsed->window, 4660u);
    EXPECT_EQ(parsed->process_id, 991u);
    EXPECT_EQ(parsed->document_id, -200);
    EXPECT_EQ(parsed->video_id, -19121);
    EXPECT_EQ(parsed->screen_rect, (video_dom::rect_t {29, 203, 1802, 1201}));
  }

  TEST(VideoDomClientProtocol, VerifiedClientBoundsAndClippingBelongToTheGeometry) {
    const std::string head = "SUNSHINE_VIDEO_DOM_V3\t1\tok\t123\t456\t7\t8\t10\t20\t500\t300\t41";
    const auto parse = [&](std::string suffix) { return video_dom::detail::parse_protocol_record(head + suffix); };
    const auto record = parse("\t-10\t-4\t600\t400\t1");
    ASSERT_TRUE(record);
    EXPECT_TRUE(record->clipped);
    EXPECT_EQ(record->media_id, 41);
    EXPECT_EQ(record->browser_client, (video_dom::rect_t {-10, -4, 600, 400}));
    for (const auto suffix : {"", "\t0\t0\t600\t400", "\t0\t0\t600\t400\t2", "\t0\t0\t600\t400\t1\t1",
                              "\t12\t0\t600\t400\t1", "\t0\t0\t480\t400\t0", "\t0\t0\t600\t2147483648\t0"}) {
      EXPECT_FALSE(parse(suffix)) << suffix;
    }
    const std::string full = "SUNSHINE_VIDEO_DOM_V3\t1\tok-fullscreen\t123\t456\t7\t8\t0\t0\t3840\t2160\t41";
    EXPECT_TRUE(video_dom::detail::parse_protocol_record(full + "\t0\t0\t3840\t2160\t0"));
    EXPECT_FALSE(video_dom::detail::parse_protocol_record(full + "\t0\t0\t3840\t2160\t1"));
    EXPECT_FALSE(video_dom::detail::parse_protocol_record(full + "\t0\t0\t3900\t2160\t0"));
    const std::string ia2 = "SUNSHINE_VIDEO_DOM_V3\t2\tok\t123\t456\t-7\t-8\t10\t20\t500\t300\tia2\t0\t0\t600\t400\t1";
    const auto accessible = video_dom::detail::parse_protocol_record(ia2);
    ASSERT_TRUE(accessible);
    EXPECT_FALSE(accessible->media_id);
    EXPECT_TRUE(accessible->clipped);
    EXPECT_EQ(accessible->browser_client, (video_dom::rect_t {0, 0, 600, 400}));
    EXPECT_FALSE(video_dom::detail::parse_protocol_record(
      "SUNSHINE_VIDEO_DOM_V3\t2\tbuffering\t123\t456\t-7\t-8\t10\t20\t500\t300\tia2\t0\t0\t600\t400\t1"));
    EXPECT_FALSE(video_dom::detail::parse_protocol_record(
      "SUNSHINE_VIDEO_DOM_V3\t2\tok\t123\t456\t-7\t-8\t10\t20\t500\t300\t1\t0\t0\t600\t400\t1"));
    const auto start = std::chrono::steady_clock::now();
    video_dom::snapshot_t first {
      .status = video_dom::status_e::ok, .window = 123, .process_id = 456,
      .document_id = 7, .video_id = 8, .screen_rect = record->screen_rect,
      .received_at = start, .geometry_valid_since = start, .media_id = 41,
      .browser_client = record->browser_client, .clipped = true,
    };
    const auto since = [&]() { return video_dom::detail::continued_geometry_valid_since(&first, *record, start + 1s); };
    EXPECT_EQ(since(), start);
    first.clipped = false;
    EXPECT_EQ(since(), start + 1s);
    first.clipped = true;
    ++first.browser_client.right;
    EXPECT_EQ(since(), start + 1s);
  }

  TEST(VideoDomClientProtocol, VisibleMediaMustBelongToTheReportedPlayerAndReadyClip) {
    using video_dom::detail::parse_protocol_record;
    const std::string head = "SUNSHINE_VIDEO_DOM_V4\t8\tok\t123\t456\t7\t8\t-900\t40\t-200\t490\t";
    const std::string client = "\t-960\t0\t0\t540\t1";
    const std::string picture = "\t-900\t114\t-200\t460";
    const auto p = parse_protocol_record(head + "41" + client + picture);
    ASSERT_TRUE(p);
    EXPECT_TRUE(p->clipped);
    EXPECT_EQ(p->screen_rect, (video_dom::rect_t {-900, 40, -200, 490}));
    EXPECT_EQ(p->active_picture, (video_dom::rect_t {-900, 114, -200, 460}));
    for (const auto *media : {"0", "ia2"}) {
      EXPECT_FALSE(parse_protocol_record(head + media + client + picture));
    }
    for (const auto *invalid : {"", "\t-900\t114\t-200", "\t-900\t114\t-200\t460\t1",
                                "\t-901\t114\t-200\t460", "\t-900\t39\t-200\t460",
                                "\t-900\t114\t-199\t460", "\t-900\t114\t-200\t491",
                                "\t-900\t114\t-900\t460", "\t-900\t114\t-200\t114",
                                "\t-2147483649\t114\t-200\t460"}) {
      EXPECT_FALSE(parse_protocol_record(head + "41" + client + invalid)) << invalid;
    }
    const auto full = parse_protocol_record(
      "SUNSHINE_VIDEO_DOM_V4\t9\tok-fullscreen\t123\t456\t7\t8\t0\t0\t3840\t2160\t41"
      "\t0\t0\t3840\t2160\t0\t0\t257\t3840\t1905");
    ASSERT_TRUE(full);
    EXPECT_EQ(full->active_picture, (video_dom::rect_t {0, 257, 3840, 1905}));
  }

  TEST(VideoDomClientProtocol, NewFitIsCausalWithoutStartingANewClip) {
    const auto start = std::chrono::steady_clock::now() - 100ms;
    const auto now = start + 50ms;
    video_dom::snapshot_t previous {
      .status = video_dom::status_e::ok, .window = 123, .process_id = 456,
      .document_id = 7, .video_id = 8, .screen_rect = {0, 0, 960, 540},
      .received_at = start, .geometry_valid_since = start, .media_id = 41, .media_valid_since = start,
      .browser_client = {0, 0, 960, 540}, .active_picture = {0, 64, 960, 476},
    };
    auto p = video_dom::detail::parse_protocol_record(
      "SUNSHINE_VIDEO_DOM_V4\t9\tok\t123\t456\t7\t8\t0\t0\t960\t540\t41"
      "\t0\t0\t960\t540\t0\t0\t64\t960\t476");
    ASSERT_TRUE(p);
    using video_dom::detail::continued_geometry_valid_since;
    EXPECT_EQ(continued_geometry_valid_since(&previous, *p, now), start);
    p->active_picture = previous.screen_rect;
    EXPECT_EQ(continued_geometry_valid_since(&previous, *p, now), now);
    EXPECT_EQ(video_dom::detail::continued_media_valid_since(&previous, *p, now), start);
    previous.geometry_valid_since = now;
    previous.received_at = now;
    previous.active_picture = p->active_picture;
    EXPECT_FALSE(video_dom::detail::usable_for_content(previous, now - 1ms, now));
    EXPECT_TRUE(video_dom::detail::usable_for_content(previous, now, now));
    p->active_picture = {};
    EXPECT_EQ(continued_geometry_valid_since(&previous, *p, now + 1ms), now + 1ms);
  }

  TEST(VideoDomClientProtocol, IdenticalPictureAfterHeartbeatTimeoutNeedsFreshPixels) {
    const auto start = std::chrono::steady_clock::time_point {10s};
    const auto record = video_dom::detail::parse_protocol_record(
      "SUNSHINE_VIDEO_DOM_V4\t9\tok-fullscreen\t123\t456\t7\t8\t0\t0\t960\t540\t41"
      "\t0\t0\t960\t540\t0\t0\t64\t960\t476");
    ASSERT_TRUE(record);
    video_dom::snapshot_t previous {
      .status = record->status, .window = record->window, .process_id = record->process_id,
      .document_id = record->document_id, .video_id = record->video_id, .screen_rect = record->screen_rect,
      .received_at = start, .geometry_valid_since = start, .media_id = record->media_id, .media_valid_since = start,
      .browser_client = record->browser_client, .active_picture = record->active_picture,
    };
    using video_dom::detail::continued_geometry_valid_since;
    EXPECT_EQ(continued_geometry_valid_since(&previous, *record, start + 2500ms), start);
    const auto resumed = start + 2501ms;
    auto current = previous;
    current.received_at = resumed;
    current.geometry_valid_since = continued_geometry_valid_since(&previous, *record, resumed);
    EXPECT_EQ(current.geometry_valid_since, resumed);
    EXPECT_FALSE(video_dom::detail::usable_for_content(current, resumed - 1ms, resumed));
    EXPECT_TRUE(video_dom::detail::usable_for_content(current, resumed, resumed));
    EXPECT_EQ(continued_geometry_valid_since(&current, *record, resumed + 100ms), resumed);
  }

  TEST(VideoDomClientProtocol, ClipChangesPreserveOnlyContinuousPlayerGeometry) {
    const std::string prefix = "SUNSHINE_VIDEO_DOM_V2\t1\tok\t123\t456\t7\t8\t10\t20\t500\t300";
    for (const auto suffix : {"", "\t-1", "\t1\t2", "\t2147483648"}) {
      EXPECT_FALSE(video_dom::detail::parse_protocol_record(prefix + suffix));
    }
    const auto first = std::chrono::steady_clock::now();
    video_dom::snapshot_t previous {
      .status = video_dom::status_e::ok, .window = 123, .process_id = 456,
      .document_id = 7, .video_id = 8, .screen_rect = {10, 20, 500, 300},
      .received_at = first, .geometry_valid_since = first, .media_id = 41,
    };
    for (const auto media : {0, 42}) {
      auto record = video_dom::detail::parse_protocol_record(prefix + "\t" + std::to_string(media));
      ASSERT_TRUE(record);
      EXPECT_EQ(record->media_id, media);
      EXPECT_EQ(video_dom::detail::continued_geometry_valid_since(&previous, *record, first + 1s), first);
      ++record->video_id;
      EXPECT_EQ(video_dom::detail::continued_geometry_valid_since(&previous, *record, first + 1s), first + 1s);
      previous.media_id = media;
    }
  }

  TEST(VideoDomClientProtocol, ScrollingAdvancesGeometryButOnlyContinuousReadyMediaKeepsItsStart) {
    const auto first = std::chrono::steady_clock::now();
    const auto next = first + 10ms;
    video_dom::snapshot_t previous {
      .status = video_dom::status_e::ok, .window = 123, .process_id = 456,
      .document_id = 7, .video_id = 8, .screen_rect = {10, 20, 500, 300},
      .received_at = first, .geometry_valid_since = first, .media_id = 41, .media_valid_since = first,
    };
    video_dom::detail::protocol_record_t moved {
      .status = previous.status, .window = previous.window, .process_id = previous.process_id,
      .document_id = previous.document_id, .video_id = previous.video_id,
      .screen_rect = {10, 0, 500, 225}, .media_id = previous.media_id,
    };
    using video_dom::detail::continued_media_valid_since;
    EXPECT_EQ(video_dom::detail::continued_geometry_valid_since(&previous, moved, next), next);
    EXPECT_EQ(continued_media_valid_since(&previous, moved, next), first);
    EXPECT_EQ(continued_media_valid_since(nullptr, moved, next), next);
    EXPECT_EQ(continued_media_valid_since(&previous, moved, first + 2501ms), first + 2501ms);
    auto changed = moved;
    ++changed.video_id;
    EXPECT_EQ(continued_media_valid_since(&previous, changed, next), next);
    changed = moved;
    ++changed.document_id;
    EXPECT_EQ(continued_media_valid_since(&previous, changed, next), next);
    changed = moved;
    changed.status = video_dom::status_e::ok_fullscreen;
    EXPECT_EQ(continued_media_valid_since(&previous, changed, next), next);
    changed = moved;
    changed.media_id = 42;
    EXPECT_EQ(continued_media_valid_since(&previous, changed, next), next);
    changed.media_id = 0;
    EXPECT_EQ(continued_media_valid_since(&previous, changed, next), decltype(first) {});
    changed.media_id.reset();
    EXPECT_EQ(continued_media_valid_since(&previous, changed, next), decltype(first) {});
    previous.media_id = 0;
    EXPECT_EQ(continued_media_valid_since(&previous, moved, next), next);
    previous.status = video_dom::status_e::no_video;
    previous.media_id = moved.media_id;
    EXPECT_EQ(continued_media_valid_since(&previous, moved, next), next);
  }

  TEST(VideoDomClientProtocol, BufferingRequiresPositiveV2MediaAndKeepsTheGeometryClass) {
    const std::string suffix = "\t123\t456\t7\t8\t10\t20\t500\t300";
    using video_dom::detail::parse_protocol_record;
    const auto windowed = parse_protocol_record("SUNSHINE_VIDEO_DOM_V2\t1\tbuffering" + suffix + "\t41");
    const auto fullscreen = parse_protocol_record("SUNSHINE_VIDEO_DOM_V2\t2\tbuffering-fullscreen" + suffix + "\t41");
    ASSERT_TRUE(windowed);
    ASSERT_TRUE(fullscreen);
    EXPECT_TRUE(windowed->buffering);
    EXPECT_TRUE(fullscreen->buffering);
    EXPECT_EQ(windowed->status, video_dom::status_e::ok);
    EXPECT_EQ(fullscreen->status, video_dom::status_e::ok_fullscreen);
    EXPECT_FALSE(parse_protocol_record("SUNSHINE_VIDEO_DOM_V1\t1\tbuffering" + suffix));
    EXPECT_FALSE(parse_protocol_record("SUNSHINE_VIDEO_DOM_V2\t1\tbuffering" + suffix + "\t0"));
  }

  TEST(VideoDomClientProtocol, ParsesFullscreenProvenanceWithoutChangingFieldCount) {
    const auto parsed = video_dom::detail::parse_protocol_record(ok_fullscreen_record);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->status, video_dom::status_e::ok_fullscreen);
    EXPECT_EQ(parsed->sequence, 2u);
    EXPECT_EQ(parsed->window, 4660u);
    EXPECT_EQ(parsed->process_id, 991u);
    EXPECT_EQ(parsed->document_id, -200);
    EXPECT_EQ(parsed->video_id, -19121);
    EXPECT_EQ(parsed->screen_rect, (video_dom::rect_t {0, 0, 1920, 1080}));
    EXPECT_STREQ(
      video_dom::status_name(video_dom::status_e::ok_fullscreen),
      "ok-fullscreen"
    );
  }

  TEST(VideoDomClientProtocol, AcceptsEveryDeclaredUnavailableStatusOnlyWithZeroPayload) {
    constexpr std::string_view statuses[] {
      "no-foreground",
      "unsupported",
      "unavailable",
      "accessibility",
      "warming",
      "incomplete",
      "changed",
      "no-video",
      "ambiguous",
    };
    std::uint64_t sequence = 1;
    for (const auto status : statuses) {
      const auto line =
        "SUNSHINE_VIDEO_DOM_V1\t" + std::to_string(sequence++) + "\t" +
        std::string(status) + "\t0\t0\t0\t0\t0\t0\t0\t0";
      const auto parsed = video_dom::detail::parse_protocol_record(line);
      ASSERT_TRUE(parsed) << status;
      EXPECT_FALSE(video_dom::carries_video_geometry(parsed->status));
    }
  }

  TEST(VideoDomClientProtocol, RejectsUnknownLooseAndContradictoryRecords) {
    EXPECT_FALSE(video_dom::detail::parse_protocol_record("SUNSHINE_VIDEO_DOM_V1\t1\tfuture\t0\t0\t0\t0\t0\t0\t0\t0"));
    EXPECT_FALSE(video_dom::detail::parse_protocol_record("SUNSHINE_VIDEO_DOM_V1\t1\tno-video\t1\t0\t0\t0\t0\t0\t0\t0"));
    EXPECT_FALSE(video_dom::detail::parse_protocol_record("SUNSHINE_VIDEO_DOM_V1\t1\tok\t4660\t991\t-200\t-19121\t29\t203\t29\t1201"));
    EXPECT_FALSE(video_dom::detail::parse_protocol_record("SUNSHINE_VIDEO_DOM_V1\t1\tok-fullscreen\t0\t0\t0\t0\t0\t0\t0\t0"));
    EXPECT_FALSE(video_dom::detail::parse_protocol_record(std::string(ok_record) + "\textra"));
    EXPECT_FALSE(video_dom::detail::parse_protocol_record(std::string(ok_record) + "\r"));
    EXPECT_FALSE(video_dom::detail::parse_protocol_record("SUNSHINE_VIDEO_DOM_V1\t+1\tok\t4660\t991\t-200\t-19121\t29\t203\t1802\t1201"));
  }

  // A note says why a census found no video; it is only logged, and only a clean one is read.
  TEST(VideoDomClientProtocol, ReadsOnlyACleanNote) {
    const auto note = video_dom::detail::parse_protocol_note("SUNSHINE_VIDEO_DOM_NOTE\tcensus traversal-incomplete published=incomplete stopped=time-or-node-limit");
    ASSERT_TRUE(note);
    EXPECT_EQ(*note, "census traversal-incomplete published=incomplete stopped=time-or-node-limit");
    EXPECT_FALSE(video_dom::detail::parse_protocol_note("SUNSHINE_VIDEO_DOM_NOTE\t"));
    EXPECT_FALSE(video_dom::detail::parse_protocol_note("SUNSHINE_VIDEO_DOM_NOTE\tone\ttwo"));
    EXPECT_FALSE(video_dom::detail::parse_protocol_note("SUNSHINE_VIDEO_DOM_NOTE\t" + std::string(401, 'x')));
    EXPECT_FALSE(video_dom::detail::parse_protocol_note("SUNSHINE_VIDEO_DOM_V1\t1\tok\t0\t0\t0\t0\t0\t0\t0\t0"));
    // A note is not a record: the record parser still refuses it.
    EXPECT_FALSE(video_dom::detail::parse_protocol_record("SUNSHINE_VIDEO_DOM_NOTE\tcensus"));
  }

  TEST(VideoDomClientProtocol, RequiresExactMonotonicSequence) {
    EXPECT_TRUE(video_dom::detail::next_sequence(0, 1));
    EXPECT_TRUE(video_dom::detail::next_sequence(1, 2));
    EXPECT_FALSE(video_dom::detail::next_sequence(0, 2));
    EXPECT_FALSE(video_dom::detail::next_sequence(2, 2));
    EXPECT_FALSE(video_dom::detail::next_sequence(2, 4));
    EXPECT_FALSE(video_dom::detail::next_sequence(std::numeric_limits<std::uint64_t>::max(), 0));
  }

  TEST(VideoDomClientMapping, MapsNegativeDesktopCoordinatesAsHalfOpenPixels) {
    const auto mapped = video_dom::map_screen_rect_to_capture(
      {-1800, 100, -200, 1000},
      {-1920, 0, 0, 1080},
      1920,
      1080
    );
    ASSERT_TRUE(mapped);
    EXPECT_EQ(mapped.capture_pixels, (video_dom::rect_t {120, 100, 1720, 1000}));
    EXPECT_FLOAT_EQ(mapped.normalized.left, 120.0f / 1920.0f);
    EXPECT_FLOAT_EQ(mapped.normalized.top, 100.0f / 1080.0f);
    EXPECT_FLOAT_EQ(mapped.normalized.right, 1720.0f / 1920.0f);
    EXPECT_FLOAT_EQ(mapped.normalized.bottom, 1000.0f / 1080.0f);
  }

  TEST(VideoDomClientMapping, ClipsOnePixelEndpointRounding) {
    const auto mapped = video_dom::map_screen_rect_to_capture(
      {-1, -1, 1921, 1081},
      {0, 0, 1920, 1080},
      1920,
      1080
    );
    ASSERT_TRUE(mapped);
    EXPECT_EQ(mapped.capture_pixels, (video_dom::rect_t {0, 0, 1920, 1080}));
    EXPECT_EQ(mapped.normalized, (video_dom::normalized_rect_t {0, 0, 1, 1}));
  }

  TEST(VideoDomClientMapping, RejectsLargerOverflowExtentMismatchAndRotation) {
    EXPECT_EQ(
      video_dom::map_screen_rect_to_capture(
        {-1920, 0, 0, 1080},
        {0, 0, 1920, 1080},
        1920,
        1080
      )
        .status,
      video_dom::mapping_status_e::outside_capture
    );
    EXPECT_EQ(
      video_dom::map_screen_rect_to_capture(
        {-2, 0, 1920, 1080},
        {0, 0, 1920, 1080},
        1920,
        1080
      )
        .status,
      video_dom::mapping_status_e::outside_capture
    );
    EXPECT_EQ(
      video_dom::map_screen_rect_to_capture(
        {0, 0, 1920, 1080},
        {0, 0, 2560, 1440},
        1920,
        1080
      )
        .status,
      video_dom::mapping_status_e::extent_mismatch
    );
    EXPECT_EQ(
      video_dom::map_screen_rect_to_capture(
        {0, 0, 1920, 1080},
        {0, 0, 1920, 1080},
        1920,
        1080,
        video_dom::rotation_e::rotate_90
      )
        .status,
      video_dom::mapping_status_e::unsupported_rotation
    );
  }

  TEST(VideoDomClientSnapshot, UsabilityRequiresCompleteFreshOkIdentity) {
    const auto now = std::chrono::steady_clock::now();
    video_dom::snapshot_t snapshot {
      .status = video_dom::status_e::ok,
      .generation = 9,
      .helper_sequence = 3,
      .window = 7,
      .process_id = 8,
      .document_id = -9,
      .video_id = -10,
      .screen_rect = {0, 0, 1920, 1080},
      .received_at = now - 2s,
      .geometry_valid_since = now - 4s,
    };
    EXPECT_TRUE(video_dom::usable(snapshot, now));
    snapshot.status = video_dom::status_e::ok_fullscreen;
    EXPECT_TRUE(video_dom::usable(snapshot, now));
    EXPECT_FALSE(video_dom::usable(snapshot, now - 2001ms));
    EXPECT_FALSE(video_dom::usable(snapshot, now + 501ms));
    snapshot.status = video_dom::status_e::warming;
    EXPECT_FALSE(video_dom::usable(snapshot, now));
  }

  TEST(VideoDomClientSnapshot, PausedContentUsesContinuousGeometryNotLatestHeartbeat) {
    const auto helper_received = std::chrono::steady_clock::now();
    video_dom::snapshot_t snapshot {
      .status = video_dom::status_e::ok,
      .generation = 1,
      .helper_sequence = 1,
      .window = 7,
      .process_id = 8,
      .document_id = -9,
      .video_id = -10,
      .screen_rect = {0, 0, 1920, 1080},
      .received_at = helper_received,
      .geometry_valid_since = helper_received - 5s,
    };
    const auto paused_desktop = helper_received - 1s;
    const auto later_cursor = helper_received + 1s;
    EXPECT_TRUE(
      video_dom::detail::usable_for_content(snapshot, paused_desktop, later_cursor)
    );
    EXPECT_FALSE(
      video_dom::detail::usable_for_content(snapshot, std::nullopt, later_cursor)
    );
    EXPECT_TRUE(video_dom::usable(snapshot, later_cursor));
  }

  TEST(VideoDomClientSnapshot, GeometryMustPredateContentAndLatestHeartbeatMustStayFresh) {
    const auto now = std::chrono::steady_clock::now();
    video_dom::snapshot_t snapshot {
      .status = video_dom::status_e::ok,
      .generation = 1,
      .helper_sequence = 1,
      .window = 7,
      .process_id = 8,
      .document_id = -9,
      .video_id = -10,
      .screen_rect = {0, 0, 1920, 1080},
      .received_at = now - 100ms,
      .geometry_valid_since = now - 1s,
    };
    EXPECT_FALSE(
      video_dom::detail::usable_for_content(snapshot, now - 2s, now)
    );
    EXPECT_FALSE(
      video_dom::detail::usable_for_content(snapshot, now + 1ms, now)
    );

    snapshot.received_at = now - 2501ms;
    EXPECT_FALSE(
      video_dom::detail::usable_for_content(snapshot, now - 500ms, now)
    );
  }

  TEST(VideoDomClientSnapshot, ContinuousGeometryResetsOnAnyIdentityRectOrStatusChange) {
    const auto first_seen = std::chrono::steady_clock::now();
    const video_dom::detail::protocol_record_t record {
      .status = video_dom::status_e::ok,
      .sequence = 2,
      .window = 7,
      .process_id = 8,
      .document_id = -9,
      .video_id = -10,
      .screen_rect = {0, 0, 1920, 1080},
    };
    video_dom::snapshot_t previous {
      .status = video_dom::status_e::ok,
      .window = record.window,
      .process_id = record.process_id,
      .document_id = record.document_id,
      .video_id = record.video_id,
      .screen_rect = record.screen_rect,
      .received_at = first_seen,
      .geometry_valid_since = first_seen,
    };
    const auto heartbeat = first_seen + 1s;
    EXPECT_EQ(
      video_dom::detail::continued_geometry_valid_since(&previous, record, heartbeat),
      first_seen
    );

    auto changed = record;
    changed.screen_rect.right += 1;
    EXPECT_EQ(
      video_dom::detail::continued_geometry_valid_since(&previous, changed, heartbeat),
      heartbeat
    );
    changed = record;
    changed.window += 1;
    EXPECT_EQ(
      video_dom::detail::continued_geometry_valid_since(&previous, changed, heartbeat),
      heartbeat
    );
    changed = record;
    changed.process_id += 1;
    EXPECT_EQ(
      video_dom::detail::continued_geometry_valid_since(&previous, changed, heartbeat),
      heartbeat
    );
    changed = record;
    changed.document_id -= 1;
    EXPECT_EQ(
      video_dom::detail::continued_geometry_valid_since(&previous, changed, heartbeat),
      heartbeat
    );
    changed = record;
    changed.video_id -= 1;
    EXPECT_EQ(
      video_dom::detail::continued_geometry_valid_since(&previous, changed, heartbeat),
      heartbeat
    );
    changed = record;
    changed.status = video_dom::status_e::ok_fullscreen;
    EXPECT_EQ(
      video_dom::detail::continued_geometry_valid_since(&previous, changed, heartbeat),
      heartbeat
    );
    previous.status = video_dom::status_e::ok_fullscreen;
    EXPECT_EQ(
      video_dom::detail::continued_geometry_valid_since(&previous, changed, heartbeat),
      first_seen
    );
    previous.status = video_dom::status_e::ok;
    changed = record;
    changed.status = video_dom::status_e::changed;
    EXPECT_EQ(
      video_dom::detail::continued_geometry_valid_since(&previous, changed, heartbeat),
      std::chrono::steady_clock::time_point {}
    );
    previous.status = video_dom::status_e::stale;
    EXPECT_EQ(
      video_dom::detail::continued_geometry_valid_since(&previous, record, heartbeat),
      heartbeat
    );
  }

  TEST(VideoDomClientSnapshot, GeometryRunTokenRejectsAbaAndSurvivesHeartbeat) {
    const auto first_seen = std::chrono::steady_clock::time_point {10s};
    const video_dom::detail::protocol_record_t a {
      .status = video_dom::status_e::ok,
      .sequence = 1u,
      .window = 7u,
      .process_id = 8u,
      .document_id = -9,
      .video_id = -10,
      .screen_rect = {0, 0, 1920, 1080},
    };
    video_dom::snapshot_t previous_a {
      .status = a.status,
      .window = a.window,
      .process_id = a.process_id,
      .document_id = a.document_id,
      .video_id = a.video_id,
      .screen_rect = a.screen_rect,
      .received_at = first_seen,
      .geometry_valid_since = first_seen,
    };

    auto b = a;
    b.sequence = 2u;
    b.screen_rect.left += 100;
    b.screen_rect.right += 100;
    const auto b_seen = first_seen + 100ms;
    const auto b_run = video_dom::detail::continued_geometry_valid_since(
      &previous_a,
      b,
      b_seen
    );
    ASSERT_EQ(b_run, b_seen);
    const video_dom::snapshot_t previous_b {
      .status = b.status,
      .window = b.window,
      .process_id = b.process_id,
      .document_id = b.document_id,
      .video_id = b.video_id,
      .screen_rect = b.screen_rect,
      .received_at = b_seen,
      .geometry_valid_since = b_run,
    };

    auto returned_a = a;
    returned_a.sequence = 3u;
    const auto second_a_seen = b_seen + 100ms;
    const auto second_a_run = video_dom::detail::continued_geometry_valid_since(
      &previous_b,
      returned_a,
      second_a_seen
    );
    EXPECT_EQ(second_a_run, second_a_seen);
    EXPECT_NE(second_a_run, previous_a.geometry_valid_since);

    const video_dom::snapshot_t current_a {
      .status = returned_a.status,
      .window = returned_a.window,
      .process_id = returned_a.process_id,
      .document_id = returned_a.document_id,
      .video_id = returned_a.video_id,
      .screen_rect = returned_a.screen_rect,
      .received_at = second_a_seen,
      .geometry_valid_since = second_a_run,
    };
    returned_a.sequence = 4u;
    EXPECT_EQ(
      video_dom::detail::continued_geometry_valid_since(
        &current_a,
        returned_a,
        second_a_seen + 1s
      ),
      second_a_run
    );
  }

  TEST(VideoDomClientLifecycle, ReacquireDuringJoinRestartsOnlyAfterOldWorkerStops) {
    video_dom::detail::lifecycle_t lifecycle;

    EXPECT_EQ(
      lifecycle.acquire(),
      video_dom::detail::lifecycle_action_e::start_worker
    );
    EXPECT_EQ(
      lifecycle.release(),
      video_dom::detail::lifecycle_action_e::stop_worker
    );
    EXPECT_EQ(
      lifecycle.acquire(),
      video_dom::detail::lifecycle_action_e::none
    );
    EXPECT_EQ(
      lifecycle.worker_stopped(),
      video_dom::detail::lifecycle_action_e::start_worker
    );
  }

  TEST(VideoDomClientLifecycle, LeaseDroppedDuringJoinLeavesControllerStopped) {
    video_dom::detail::lifecycle_t lifecycle;

    EXPECT_EQ(
      lifecycle.acquire(),
      video_dom::detail::lifecycle_action_e::start_worker
    );
    EXPECT_EQ(
      lifecycle.release(),
      video_dom::detail::lifecycle_action_e::stop_worker
    );
    EXPECT_EQ(
      lifecycle.acquire(),
      video_dom::detail::lifecycle_action_e::none
    );
    EXPECT_EQ(
      lifecycle.release(),
      video_dom::detail::lifecycle_action_e::none
    );
    EXPECT_EQ(
      lifecycle.worker_stopped(),
      video_dom::detail::lifecycle_action_e::publish_stopped
    );
    EXPECT_EQ(
      lifecycle.acquire(),
      video_dom::detail::lifecycle_action_e::start_worker
    );
  }

  TEST(VideoDomClientLifecycle, FailedFirstStartCanBeRolledBackAndRetried) {
    video_dom::detail::lifecycle_t lifecycle;

    EXPECT_EQ(
      lifecycle.acquire(),
      video_dom::detail::lifecycle_action_e::start_worker
    );
    lifecycle.worker_start_failed();
    EXPECT_EQ(
      lifecycle.release(),
      video_dom::detail::lifecycle_action_e::publish_stopped
    );
    EXPECT_EQ(
      lifecycle.acquire(),
      video_dom::detail::lifecycle_action_e::start_worker
    );
  }

  TEST(VideoDomClientLifecycle, FailedRestartPreservesExistingLeaseAndAllowsRetry) {
    video_dom::detail::lifecycle_t lifecycle;

    EXPECT_EQ(
      lifecycle.acquire(),
      video_dom::detail::lifecycle_action_e::start_worker
    );
    EXPECT_EQ(
      lifecycle.release(),
      video_dom::detail::lifecycle_action_e::stop_worker
    );
    EXPECT_EQ(
      lifecycle.acquire(),
      video_dom::detail::lifecycle_action_e::none
    );
    EXPECT_EQ(
      lifecycle.worker_stopped(),
      video_dom::detail::lifecycle_action_e::start_worker
    );
    lifecycle.worker_start_failed();
    EXPECT_EQ(
      lifecycle.acquire(),
      video_dom::detail::lifecycle_action_e::start_worker
    );
  }
}  // namespace
