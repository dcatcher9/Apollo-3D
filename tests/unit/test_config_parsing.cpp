#include "src/config.h"
#include "src/config_numbers.h"
#include "src/stereo_depth_settings.h"

#include <climits>
#include <string>
#include <utility>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

TEST(ConfigParsing, BooleanOptionsRequireACompleteToken) {
  for (const auto *value : {"1", " true ", "Yes", "ON", "Enable", "ENABLED\t"}) {
    EXPECT_EQ(config::parse_bool(value), true) << value;
  }
  for (const auto *value : {"0", " false ", "No", "Off", "Disable", "DISABLED\t"}) {
    EXPECT_EQ(config::parse_bool(value), false) << value;
  }
  for (const auto *value : {"", " ", "10", "-1", "01", "off1", "enabled later"}) {
    EXPECT_FALSE(config::parse_bool(value).has_value()) << value;
  }
}

TEST(ConfigParsing, PreservesFullMonitorIdentityThroughFileAndSurfaceParsing) {
  const std::string path = R"(\\?\DISPLAY#GSMC0C8#5&12ddb9ee&1&UID4352#{e6f07b5f-ee97-4a90-b076-33f57bf4eaa7})";
  auto parsed = config::parse_config(
    "local_monitor_enabled = enabled\r\n"
    "local_monitor_display_id = " + path + "  # selected physical monitor\r\n"
    "local_monitor_emitter_port = COM7\r\n"
  );
  ASSERT_TRUE(parsed.contains("local_monitor_display_id"));
  EXPECT_EQ(parsed.at("local_monitor_display_id"), path);
  const auto monitor = config::parse_local_monitor_config(parsed);
  EXPECT_TRUE(monitor.enabled);
  EXPECT_EQ(monitor.display_id, path);
}

TEST(ConfigParsing, PreservesLiteralUrlFragmentsButRemovesWhitespaceDelimitedComments) {
  const auto parsed = config::parse_config(
    "# comment-only line\n"
    "source_url = https://example.test/watch#chapter#anchor\n"
    "sunshine_name = XR host  # user-facing name\n"
    "output_name = monitor#instance\t# selected connector\n"
  );
  ASSERT_EQ(parsed.size(), 3u);
  EXPECT_EQ(parsed.at("source_url"), "https://example.test/watch#chapter#anchor");
  EXPECT_EQ(parsed.at("sunshine_name"), "XR host");
  EXPECT_EQ(parsed.at("output_name"), "monitor#instance");
}

TEST(ConfigParsing, PreservesQuotedHashesAndEscapedQuotesInMultilineJsonLists) {
  const auto parsed = config::parse_config(R"CONFIG(
global_prep_cmd = [
  # a complete comment line between JSON array elements
  {"do":"echo https://example.test/video#chapter", "undo":"echo value # literal"}, # actual inline comment
  {"do":"echo \"quoted # fragment\"", "undo":"C:\\Games\\name#edition"}
]
sunshine_name = Still parsed # trailing comment
)CONFIG");
  ASSERT_TRUE(parsed.contains("global_prep_cmd"));
  const auto commands = nlohmann::json::parse(parsed.at("global_prep_cmd"));
  ASSERT_EQ(commands.size(), 2u);
  EXPECT_EQ(commands[0].at("do"), "echo https://example.test/video#chapter");
  EXPECT_EQ(commands[0].at("undo"), "echo value # literal");
  EXPECT_EQ(commands[1].at("do"), "echo \"quoted # fragment\"");
  EXPECT_EQ(commands[1].at("undo"), R"(C:\Games\name#edition)");
  EXPECT_EQ(parsed.at("sunshine_name"), "Still parsed");
}

TEST(ConfigParsing, BracketsInsideQuotedListStringsAreText) {
  const auto parsed = config::parse_config(R"CONFIG(
global_prep_cmd = [{"do":"echo ]","undo":"echo [ \"[\" ["}]
sunshine_name = Still parsed
)CONFIG");
  ASSERT_TRUE(parsed.contains("global_prep_cmd"));
  const auto commands = nlohmann::json::parse(parsed.at("global_prep_cmd"));
  ASSERT_EQ(commands.size(), 1u);
  EXPECT_EQ(commands[0].at("do"), "echo ]");
  EXPECT_EQ(commands[0].at("undo"), "echo [ \"[\" [");
  EXPECT_EQ(parsed.at("sunshine_name"), "Still parsed");
}

TEST(ConfigParsing, AnUnclosedListLosesOnlyItsOwnOption) {
  const auto parsed = config::parse_config(
    "resolutions = [1920x1080, 1280x720\n"
    "sunshine_name = Still parsed\n"
    "fps = [60, 90]\n"
  );
  EXPECT_FALSE(parsed.contains("resolutions"));
  EXPECT_EQ(parsed.at("sunshine_name"), "Still parsed");
  EXPECT_EQ(parsed.at("fps"), "[60, 90]");
}

TEST(ConfigParsing, ALoneCarriageReturnEndsALineWithoutEatingTheNextCharacter) {
  const auto parsed = config::parse_config("sunshine_name = one\rfps = [60]\r");
  EXPECT_EQ(parsed.at("sunshine_name"), "one");
  EXPECT_EQ(parsed.at("fps"), "[60]");
}

TEST(ConfigParsing, QuotedScalarHashSurvivesBeforeAnActualInlineComment) {
  const auto parsed = config::parse_config("sunshine_name = \"Display # one\" # comment\r\n");
  EXPECT_EQ(parsed.at("sunshine_name"), "\"Display # one\"");
}

TEST(ConfigParsing, BlankAndCommentOnlyCrLfLinesKeepOrdinaryOptionsIntact) {
  const auto parsed = config::parse_config(
    "\r\n"
    "  # indented whole-line comment\r\n"
    "\t\r\n"
    "sunshine_name = XR host\r\n"
    "# another whole-line comment\r\n"
    "max_bitrate = 0\r\n"
    "output_name = ordinary-monitor\r\n"
  );
  ASSERT_EQ(parsed.size(), 3u);
  EXPECT_EQ(parsed.at("sunshine_name"), "XR host");
  EXPECT_EQ(parsed.at("max_bitrate"), "0");
  EXPECT_EQ(parsed.at("output_name"), "ordinary-monitor");
}

TEST(ConfigParsing, NumericOptionsRequireCompleteRepresentableValues) {
  using config::detail::parse_number;
  EXPECT_EQ(parse_number<int>(" -2147483648 "), INT_MIN);
  EXPECT_EQ(parse_number<int>(" \"0xA\" "), 10);
  EXPECT_EQ(parse_number<int>("0X7fffffff"), INT_MAX);
  EXPECT_EQ(parse_number<int>("+23"), 23);
  for (const auto *value : {"", " \" \"", "\"42", "7junk", "0x", "0x-1", "0xGG", "0x1000000000",
                            "2147483648", "-2147483649", "+-1", "9999999999999999999999999"}) {
    EXPECT_FALSE(parse_number<int>(value)) << value;
  }
  EXPECT_EQ(parse_number<double>(" +2.49e1 "), 24.9);
  for (const auto *value : {"1.5fps", "1,2", "nan", "-inf", "1e999", "1e-9999"}) {
    EXPECT_FALSE(parse_number<double>(value)) << value;
  }
}

TEST(ConfigParsing, ADepthCountsOnlyWithBothItsNumbersAndInRange) {
  const auto parse = [](const std::string &front, const std::string &behind, const std::string &width) {
    std::string contents;
    for (const auto &[name, value] : {std::pair {"local_ar_host_depth_front = ", front}, {"local_ar_host_depth_behind = ", behind}, {"local_ar_screen_width = ", width}}) {
      if (!value.empty()) {
        contents += name + value + "\n";
      }
    }
    auto options = config::parse_config(contents);
    const auto saved = config::parse_screen_depth(options, stereo_depth_settings::screen_e::local_ar);
    // Also a value that does not count is not an unknown option.
    EXPECT_TRUE(options.empty()) << contents;
    return saved;
  };

  const auto saved = parse("4.5", "1.0", "2.45");
  ASSERT_TRUE(saved.depth[0]);
  EXPECT_FALSE(saved.depth[1]);
  EXPECT_EQ(*saved.depth[0], (stereo_depth::setting_t {4.5f, 1.0f}));
  EXPECT_EQ(saved.width, 2.45);
  for (const auto &[front, behind] : {std::pair {"0", "0"}, {"0.0", "3.1"}, {"12.0", "0.0"}, {"8.9", "3.1"}, {"\"5\"", "+1"}}) {
    EXPECT_TRUE(parse(front, behind, "").depth[0]) << front << ", " << behind;
  }
  for (const auto &[front, behind] : {std::pair {"", ""}, {"4.5", ""}, {"", "1.0"}, {"4,5", "1.0"}, {"4.5", "far"}, {"4.5 %", "1.0"}, {"nan", "1.0"}, {"inf", "0.0"}, {"-1.0", "0.0"}, {"12.1", "0.0"}, {"4.5", "3.2"}, {"4.5", "-0.1"}, {"9.0", "3.1"}}) {
    const auto refused = parse(front, behind, "2.4");
    EXPECT_FALSE(refused.depth[0]) << front << ", " << behind;
    // The width is a value of its own.
    EXPECT_EQ(refused.width, 2.4) << front << ", " << behind;
  }
  for (const auto *width : {"", "0", "0.1", "31", "-2", "2.4 m", "nan"}) {
    const auto unknown = parse("4.5", "1.0", width);
    EXPECT_EQ(unknown.width, 0.0) << width;
    EXPECT_TRUE(unknown.depth[0]) << width;
  }
  for (const auto &[width, metres] : {std::pair {"0.2", 0.2}, {"30", 30.0}}) {
    EXPECT_EQ(parse("", "", width).width, metres);
  }
}

TEST(ConfigParsing, ExplicitBindingsOverrideDefaultsAndInvalidListsAreAtomic) {
  std::unordered_map<int, int> bindings {{0x10, 0xA0}, {0x11, 0xA2}};
  auto parsed = config::parse_config(
    "keybindings = [\n"
    "  0x10, \"0xA1\", # press right Shift instead ]\n"
    "  0xB, 12, 11, 0xD\n"
    "] # note = ignored\n"
    "sunshine_name = next\n"
  );
  ASSERT_EQ(parsed.size(), 2u);
  EXPECT_EQ(parsed.at("sunshine_name"), "next");
  ASSERT_TRUE(config::detail::apply_keybindings(parsed.at("keybindings"), bindings));
  EXPECT_EQ(bindings.at(0x10), 0xA1);
  EXPECT_EQ(bindings.at(0x11), 0xA2);
  EXPECT_EQ(bindings.at(11), 13);
  const auto expected = bindings;
  for (const auto *bad : {"[16,1,2]", "[16,1,,2]", "[16,1,2,256]", "[16,1,2,0xGG]", "[-1,8]", "[16,1"}) {
    EXPECT_FALSE(config::detail::apply_keybindings(bad, bindings)) << bad;
    EXPECT_EQ(bindings, expected);
  }
}

TEST(ConfigParsing, KeyRepeatMustHaveARepresentableNonzeroDelay) {
  using config::detail::repeat_period;
  EXPECT_FALSE(repeat_period(0));
  EXPECT_FALSE(repeat_period(-1));
  EXPECT_FALSE(repeat_period(1e-300));
  EXPECT_FALSE(repeat_period(1e12));
  ASSERT_TRUE(repeat_period(24.9));
  EXPECT_DOUBLE_EQ(repeat_period(24.9)->count(), 1.0 / 24.9);
}
