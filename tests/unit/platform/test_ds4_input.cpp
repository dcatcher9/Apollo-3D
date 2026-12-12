#include "src/platform/windows/ds4_input.h"

#include <gtest/gtest.h>
#include <limits>

using platf::detail::ds4_contacts_t;

TEST(Ds4Input, DuplicateDownKeepsSlotAndTrackingNumber) {
  ds4_contacts_t fingers;
  ASSERT_EQ(fingers.press(0), 0u);
  const auto first = fingers.tracking(0);
  EXPECT_EQ(fingers.press(0), 0u);
  EXPECT_EQ(fingers.tracking(0), first);
  EXPECT_EQ(fingers.press(UINT32_MAX), 1u);
  EXPECT_NE(fingers.tracking(1), first);
  EXPECT_FALSE(fingers.press(3));
  EXPECT_EQ(fingers.press(UINT32_MAX), 1u);
  EXPECT_EQ(fingers.release(0), 0u);
  EXPECT_FALSE(fingers.release(0));
  EXPECT_EQ(fingers.tracking(0), first | 0x80);
  EXPECT_EQ(fingers.press(4), 0u);
  EXPECT_NE(fingers.tracking(0), first);
}

TEST(Ds4Input, TrackingWrapNeverReusesAStillHeldContact) {
  ds4_contacts_t fingers;
  ASSERT_EQ(fingers.press(17), 0u);
  for (unsigned i = 0; i < 512; ++i) {
    ASSERT_EQ(fingers.press(42), 1u);
    EXPECT_LT(fingers.tracking(1), 0x80);
    EXPECT_NE(fingers.tracking(0), fingers.tracking(1));
    ASSERT_EQ(fingers.release(42), 1u);
  }
  fingers.cancel_all();
  EXPECT_FALSE(fingers.find(17));
  EXPECT_TRUE(fingers.tracking(0) & 0x80);
  EXPECT_TRUE(fingers.tracking(1) & 0x80);
  EXPECT_EQ(fingers.press(42), 0u);
  fingers = {};
  EXPECT_FALSE(fingers.find(42));
  EXPECT_EQ(fingers.tracking(0), 0x80);
}

TEST(Ds4Input, CoordinatesStayInsideThePadAndPackIntoTwelveBits) {
  const auto unpack = [](float x, float y) {
    const auto bytes = platf::detail::ds4_touch_bytes(x, y);
    return std::pair {bytes[0] | ((bytes[1] & 15) << 8), (bytes[1] >> 4) | (bytes[2] << 4)};
  };
  EXPECT_EQ(unpack(0, 0), std::make_pair(0, 0));
  EXPECT_EQ(unpack(0.5f, 0.5f), std::make_pair(960, 471));
  EXPECT_EQ(unpack(1, 1), std::make_pair(1919, 942));
  EXPECT_EQ(unpack(-3, 7), std::make_pair(0, 942));
  EXPECT_EQ(unpack(NAN, INFINITY), std::make_pair(0, 0));
}

TEST(Ds4Input, MotionPreservesCalibrationAndSaturatesBeforeIntegerConversion) {
  using platf::detail::ds4_calibrate;
  EXPECT_EQ(ds4_calibrate(8192.75f, -42, 1.014614f), static_cast<int>(8150 / 1.014614f));
  EXPECT_EQ(ds4_calibrate(-15.9f, 1, 0.977596f), static_cast<int>(-14 / 0.977596f));
  EXPECT_EQ(ds4_calibrate(std::numeric_limits<float>::max(), 0, 1), INT16_MAX);
  EXPECT_EQ(ds4_calibrate(-INFINITY, 0, 1), INT16_MIN);
  EXPECT_EQ(ds4_calibrate(NAN, 1, 1), 0);
}
