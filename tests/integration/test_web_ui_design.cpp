/**
 * @file tests/integration/test_web_ui_design.cpp
 * @brief Guards the shared Moonlight 3D/Sunshine 3D UI design contract against drift.
 */
#include "../tests_common.h"
#include "src/config.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <ranges>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {
  namespace fs = std::filesystem;

  const fs::path web_root =
    fs::path(SUNSHINE_SOURCE_DIR) / "src_assets/common/assets/web";

  std::string read_source(const fs::path &path) {
    std::ifstream stream(path, std::ios::binary);
    EXPECT_TRUE(stream.is_open()) << "Unable to read " << path;
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
  }

  // The pages show their own text through vue-i18n keys in public/assets/locale/en.json, so a
  // design assertion about visible text accepts the literal or a reference to a key whose
  // English text contains it.
  std::vector<std::string> english_keys_containing(std::string_view text, const bool whole = false) {
    static const auto messages = nlohmann::json::parse(read_source(web_root / "public/assets/locale/en.json"));
    std::vector<std::string> keys;
    for (const auto &[section, entries] : messages.items()) {
      if (!entries.is_object()) {
        continue;
      }
      for (const auto &[name, value] : entries.items()) {
        const auto *english = value.is_string() ? &value.get_ref<const std::string &>() : nullptr;
        if (english && (whole ? *english == text : english->find(text) != std::string::npos)) {
          keys.push_back(section + "." + name);
        }
      }
    }
    return keys;
  }

  std::size_t find_shown(const std::string &source, std::string_view text, std::size_t from = 0) {
    auto found = source.find(text, from);
    for (const auto &key : english_keys_containing(text)) {
      found = std::min({found, source.find("'" + key + "'", from), source.find("\"" + key + "\"", from)});
    }
    return found;
  }

  // The text as an attribute's value: attribute="text" or :attribute="$t('key')".
  std::size_t find_shown_attribute(const std::string &source, std::string_view attribute, std::string_view text) {
    auto found = source.find(std::string(attribute) + "=\"" + std::string(text) + "\"");
    for (const auto &key : english_keys_containing(text, true)) {
      found = std::min(found, source.find(":" + std::string(attribute) + "=\"$t('" + key + "')\""));
    }
    return found;
  }

  // The text as an element's whole content: >text</tag> or {{ $t('key') }}</tag>, where the
  // formatter may put the closing tag on the line after the interpolation.
  std::size_t find_shown_element(const std::string &source, std::string_view text, std::string_view closing) {
    auto found = source.find(">" + std::string(text) + std::string(closing));
    for (const auto &key : english_keys_containing(text, true)) {
      const auto shown = "$t('" + key + "') }}";
      for (auto at = source.find(shown); at != std::string::npos; at = source.find(shown, at + 1u)) {
        const auto after = source.find_first_not_of(" \t\r\n", at + shown.size());
        if (after != std::string::npos && source.compare(after, closing.size(), closing) == 0) {
          found = std::min(found, at);
          break;
        }
      }
    }
    return found;
  }

  std::vector<fs::path> styled_sources() {
    std::vector<fs::path> result;
    for (const auto &entry : fs::recursive_directory_iterator(web_root)) {
      if (!entry.is_regular_file()) {
        continue;
      }

      const auto extension = entry.path().extension();
      if (extension == ".html" || extension == ".vue" || extension == ".css") {
        result.push_back(entry.path());
      }
    }
    return result;
  }

  std::vector<std::string> style_blocks(const fs::path &path) {
    const auto source = read_source(path);
    if (path.extension() == ".css") {
      return {source};
    }

    std::vector<std::string> blocks;
    static const std::regex style_pattern(
      R"(<style(?:\s[^>]*)?>([\s\S]*?)</style>)",
      std::regex::icase
    );
    for (std::sregex_iterator it(source.begin(), source.end(), style_pattern), end;
         it != end;
         ++it) {
      blocks.push_back((*it)[1].str());
    }
    return blocks;
  }

  std::string lowercase(std::string value) {
    std::ranges::transform(value, value.begin(), [](const unsigned char character) {
      return static_cast<char>(std::tolower(character));
    });
    return value;
  }
}  // namespace

TEST(WebUiDesign, DeclaresSharedPaletteAndScales) {
  const auto css = read_source(web_root / "public/assets/css/apollo.css");

  const std::vector<std::string_view> required_contract {
    "--apollo-surface: #131d26",
    "--apollo-surface-raised: #1c2a35",
    "--apollo-surface-sunken: #0b1219",
    "--apollo-border: #2a3945",
    "--apollo-accent: #63e5cc",
    "--apollo-accent-bright: #a0f4e3",
    "--apollo-accent-deep: #193e40",
    "--apollo-text-primary: #ffffff",
    "--apollo-text-secondary: #b0b9c6",
    "--apollo-text-disabled: #71808f",
    "--apollo-status-ok: #67dfab",
    "--apollo-status-warn: #e0b020",
    "--apollo-danger: #ffb4ab",
    "--apollo-danger-container: #6d3a3e",
    "--apollo-text-caption: 0.875rem",
    "--apollo-text-body: 1rem",
    "--apollo-text-emphasis: 1.1875rem",
    "--apollo-text-title: 1.4375rem",
    "--apollo-text-display: 1.75rem",
    "--apollo-radius-control: 8px",
    "--apollo-radius-card: 14px",
    "--apollo-radius-pill: 24px",
    "--apollo-space-xs: 4px",
    "--apollo-space-sm: 8px",
    "--apollo-space-md: 12px",
    "--apollo-space-lg: 18px",
    "--apollo-space-xl: 24px",
    "--apollo-control-compact: 40px",
    "--apollo-control-standard: 56px",
    "--apollo-control-primary: 64px",
    "--apollo-icon-inline: 32px",
    "--apollo-icon-tile: 48px",
    "--apollo-active: var(--apollo-accent)",
  };

  for (const auto declaration : required_contract) {
    EXPECT_NE(css.find(declaration), std::string::npos)
      << "Missing shared design declaration: " << declaration;
  }
}

TEST(WebUiDesign, EveryApolloVariableUseHasADeclaration) {
  static const std::regex definition_pattern(R"((--apollo-[a-z0-9-]+)\s*:)");
  static const std::regex use_pattern(R"(var\((--apollo-[a-z0-9-]+))");
  std::set<std::string> definitions;
  std::map<std::string, std::set<std::string>> uses;

  for (const auto &path : styled_sources()) {
    const auto source = read_source(path);
    for (std::sregex_iterator it(source.begin(), source.end(), definition_pattern), end;
         it != end;
         ++it) {
      definitions.insert((*it)[1].str());
    }
    for (std::sregex_iterator it(source.begin(), source.end(), use_pattern), end;
         it != end;
         ++it) {
      uses[(*it)[1].str()].insert(fs::relative(path, web_root).generic_string());
    }
  }

  for (const auto &[token, files] : uses) {
    EXPECT_TRUE(definitions.contains(token))
      << token << " is used but never declared ("
      << [&files] {
           std::ostringstream joined;
           for (const auto &file : files) {
             if (joined.tellp() > 0) {
               joined << ", ";
             }
             joined << file;
           }
           return joined.str();
         }()
      << ')';
  }
}

TEST(WebUiDesign, PageChromeUsesSemanticColorTypeAndRadiusRoles) {
  const std::map<std::string, std::set<std::string>> allowed_artwork_colors {
    {"public/assets/css/apps.css", {"#111", "#fff"}},
    {"public/assets/css/pin.css", {"#fff"}},  // QR code quiet zone.
    {"troubleshooting.html", {"#10141b", "#d9e1ee"}},  // Log terminal.
  };
  static const std::regex color_pattern(R"(#[0-9a-fA-F]{3,8}\b)");
  static const std::regex type_pattern(R"(font-size\s*:\s*([^;]+);)");
  static const std::regex radius_pattern(R"(border-radius\s*:\s*([^;]+);)");

  for (const auto &path : styled_sources()) {
    const auto relative = fs::relative(path, web_root).generic_string();
    if (relative == "public/assets/css/apollo.css") {
      continue;  // The central token layer owns the literal declarations.
    }

    for (const auto &style : style_blocks(path)) {
      for (std::sregex_iterator it(style.begin(), style.end(), color_pattern), end;
           it != end;
           ++it) {
        const auto color = lowercase((*it)[0].str());
        const auto allowed = allowed_artwork_colors.find(relative);
        EXPECT_TRUE(
          allowed != allowed_artwork_colors.end() && allowed->second.contains(color)
        ) << relative << " introduces a raw UI color " << color;
      }

      for (std::sregex_iterator it(style.begin(), style.end(), type_pattern), end;
           it != end;
           ++it) {
        const auto value = (*it)[1].str();
        const bool artwork_scale =
          relative == "public/assets/css/apps.css" && value.starts_with("clamp(");
        EXPECT_TRUE(value.find("var(--apollo-text-") != std::string::npos || artwork_scale)
          << relative << " introduces a raw type step: " << value;
      }

      for (std::sregex_iterator it(style.begin(), style.end(), radius_pattern), end;
           it != end;
           ++it) {
        const auto value = (*it)[1].str();
        EXPECT_TRUE(
          value.find("var(--apollo-radius-") != std::string::npos || value == "50%"
        ) << relative << " introduces a raw radius: " << value;
      }
    }
  }
}

TEST(WebUiDesign, PairingKeepsPinPrimaryAndQrSecondary) {
  const auto source = read_source(web_root / "PinPage.vue");
  const auto pin = source.find("id=\"PIN\"");
  const auto qr = find_shown(source, "Scan QR code");

  ASSERT_NE(pin, std::string::npos);
  ASSERT_NE(qr, std::string::npos);
  EXPECT_LT(pin, qr);
  EXPECT_NE(source.find("@submit.prevent=\"pairWithPin\""), std::string::npos);
}

TEST(WebUiDesign, AuthenticationEntriesUseSharedLayouts) {
  const auto login = read_source(web_root / "LoginPage.vue");
  const auto welcome = read_source(web_root / "WelcomePage.vue");

  EXPECT_NE(login.find("apollo-auth-shell is-compact"), std::string::npos);
  EXPECT_NE(welcome.find("apollo-auth-shell"), std::string::npos);
}

TEST(WebUiDesign, PresentsSunshineAndMoonlightBrandPair) {
  const auto navbar = read_source(web_root / "Navbar.vue");
  const auto header = read_source(web_root / "template_header.html");
  const auto pairing = read_source(web_root / "PinPage.vue");

  EXPECT_NE(navbar.find("<strong>Sunshine 3D</strong>"), std::string::npos);
  EXPECT_NE(navbar.find("logo-sunshine3d-45.png"), std::string::npos);
  EXPECT_NE(header.find("<title>Sunshine 3D</title>"), std::string::npos);
  EXPECT_NE(header.find("images/sunshine3d.ico"), std::string::npos);
  EXPECT_NE(find_shown(pairing, "Pair Moonlight 3D"), std::string::npos);

  EXPECT_TRUE(fs::exists(web_root / "public/images/logo-sunshine3d-45.png"));
  EXPECT_TRUE(fs::exists(web_root / "public/images/sunshine3d.ico"));
  EXPECT_EQ(find_shown(navbar, "Apollo XR"), std::string::npos);
  EXPECT_EQ(find_shown(pairing, "Pair Artemis"), std::string::npos);
}

TEST(WebUiDesign, NavbarReadsOnlyTheSignedInHostVersion) {
  const auto navbar = read_source(web_root / "Navbar.vue");
  const auto http = read_source(fs::path(SUNSHINE_SOURCE_DIR) / "src/confighttp.cpp");

  // Every page shows the version; none needs the whole configuration file for it.
  EXPECT_NE(navbar.find("getJson('./api/version')"), std::string::npos);
  EXPECT_EQ(navbar.find("./api/config"), std::string::npos);
  EXPECT_NE(http.find(R"(server.resource["^/api/version$"]["GET"] = guarded(access_e::api, getVersion);)"), std::string::npos);
}

TEST(WebUiDesign, UsesDeviceNeutralAndThreeDimensionalStatusLanguage) {
  const auto overview = read_source(web_root / "HomePage.vue");
  const auto pairing = read_source(web_root / "PinPage.vue");
  const auto essentials =
    read_source(web_root / "configs/tabs/Essentials.vue");

  EXPECT_NE(find_shown(overview, "Ready for 3D"), std::string::npos);
  EXPECT_NE(find_shown(overview, "3D readiness"), std::string::npos);
  EXPECT_NE(find_shown_element(pairing, "Remote devices", "</h2>"), std::string::npos);
  EXPECT_NE(find_shown_element(essentials, "3D readiness", "</p>"), std::string::npos);

  EXPECT_EQ(find_shown(overview, "Ready for XR"), std::string::npos);
  EXPECT_EQ(find_shown(overview, "XR readiness"), std::string::npos);
  EXPECT_EQ(find_shown(overview, "XR device"), std::string::npos);
  EXPECT_EQ(find_shown(pairing, "Remote XR devices"), std::string::npos);
  EXPECT_EQ(find_shown(pairing, "use XR"), std::string::npos);
}

TEST(WebUiDesign, DevicesPageOnlyEmbedsApprovedArGlasses) {
  const auto glasses =
    read_source(web_root / "configs/tabs/ArGlasses.vue");

  EXPECT_NE(
    glasses.find("if (!props.embedded) return devices.value"),
    std::string::npos
  );
  EXPECT_NE(
    glasses.find(
      "devices.value.filter(device => device.decision === 'approved')"
    ),
    std::string::npos
  );
  EXPECT_NE(
    glasses.find("for (const device of visibleDevices.value)"),
    std::string::npos
  );
  EXPECT_NE(
    glasses.find("v-for=\"(group, index) in groups\""),
    std::string::npos
  );
  EXPECT_NE(
    glasses.find("v-for=\"device in group\""),
    std::string::npos
  );
  EXPECT_NE(
    glasses.find("visibleDevices.length > 0"),
    std::string::npos
  );
  EXPECT_EQ(
    glasses.find("v-for=\"device in devices\""),
    std::string::npos
  );
}

TEST(WebUiDesign, LocaleValuesDoNotExposeRetiredProductNames) {
  const std::regex retired_value {
    R"(:\s*"[^"\r\n]*(Apollo|Artemis)[^"\r\n]*")",
    std::regex::icase
  };
  const auto locale_root = web_root / "public/assets/locale";
  for (const auto &entry : fs::directory_iterator(locale_root)) {
    if (!entry.is_regular_file() || entry.path().extension() != ".json") {
      continue;
    }
    const auto locale = read_source(entry.path());
    EXPECT_FALSE(std::regex_search(locale, retired_value))
      << "Retired branding remains in a visible value in "
      << entry.path().filename();
  }
}

TEST(WebUiDesign, KeepsTaskbarRepairDirectlyUnderTheTraySetting) {
  const auto essentials =
    read_source(web_root / "configs/tabs/Essentials.vue");
  const auto tray_section = essentials.find(
    "<section class=\"settings-card settings-card-wide tray-setting\">"
  );
  const auto keep_tray =
    find_shown(essentials, "Keep Sunshine 3D in the system tray", tray_section);
  const auto repair =
    essentials.find("config.virtual_display_restart_explorer", keep_tray);
  const auto tray_section_end = essentials.find("</section>", tray_section);

  ASSERT_NE(tray_section, std::string::npos);
  ASSERT_NE(keep_tray, std::string::npos);
  ASSERT_NE(repair, std::string::npos);
  ASSERT_NE(tray_section_end, std::string::npos);
  EXPECT_LT(tray_section, keep_tray);
  EXPECT_LT(keep_tray, repair);
  EXPECT_LT(repair, tray_section_end);

  const auto virtual_display = find_shown_element(essentials, "Virtual display", "</h2>");
  const auto virtual_display_end =
    essentials.find("</section>", virtual_display);
  ASSERT_NE(virtual_display, std::string::npos);
  ASSERT_NE(virtual_display_end, std::string::npos);
  EXPECT_EQ(
    essentials.substr(
      virtual_display,
      virtual_display_end - virtual_display
    ).find("config.virtual_display_restart_explorer"),
    std::string::npos
  );
}

TEST(WebUiDesign, TaskbarRepairUiMatchesItsOptInNativeDefault) {
  const auto schema = read_source(web_root / "ConfigPage.vue");
  const auto locale =
    read_source(web_root / "public/assets/locale/en.json");
  const auto documentation =
    read_source(fs::path(SUNSHINE_SOURCE_DIR) / "docs/configuration.md");

  EXPECT_NE(
    schema.find("\"virtual_display_restart_explorer\": \"off\""),
    std::string::npos
  );
  EXPECT_NE(locale.find("\"Off by default."), std::string::npos);
  const auto setting = documentation.find("### virtual_display_restart_explorer");
  ASSERT_NE(setting, std::string::npos);
  const auto next_setting = documentation.find("\n## ", setting);
  ASSERT_NE(next_setting, std::string::npos);
  const auto section = documentation.substr(setting, next_setting - setting);
  const auto default_label = section.find("<td>Default</td>");
  const auto default_code = section.find("<code>", default_label);
  const auto default_off = section.find("off", default_code);
  const auto default_end = section.find("</code>", default_off);
  ASSERT_NE(default_label, std::string::npos);
  ASSERT_NE(default_code, std::string::npos);
  ASSERT_NE(default_off, std::string::npos);
  ASSERT_NE(default_end, std::string::npos);
  EXPECT_LT(default_label, default_code);
  EXPECT_LT(default_code, default_off);
  EXPECT_LT(default_off, default_end);
}

TEST(WebUiDesign, LocalArExclusiveDesktopUiMatchesItsDefaultOnNativePolicy) {
  const auto schema = read_source(web_root / "ConfigPage.vue");
  const auto glasses = read_source(web_root / "configs/tabs/ArGlasses.vue");
  const auto locale = read_source(web_root / "public/assets/locale/en.json");
  const auto documentation =
    read_source(fs::path(SUNSHINE_SOURCE_DIR) / "docs/configuration.md");

  EXPECT_NE(
    schema.find("\"local_ar_virtual_display_only\": \"enabled\""),
    std::string::npos
  );
  EXPECT_NE(
    glasses.find("config.local_ar_virtual_display_only"),
    std::string::npos
  );
  EXPECT_NE(locale.find("\"On by default."), std::string::npos);

  const auto setting = documentation.find("### local_ar_virtual_display_only");
  ASSERT_NE(setting, std::string::npos);
  const auto next_section = documentation.find("\n## ", setting);
  ASSERT_NE(next_section, std::string::npos);
  const auto section = documentation.substr(setting, next_section - setting);
  const auto default_label = section.find("<td>Default</td>");
  const auto default_code = section.find("<code>", default_label);
  const auto default_enabled = section.find("enabled", default_code);
  const auto default_end = section.find("</code>", default_enabled);
  ASSERT_NE(default_label, std::string::npos);
  ASSERT_NE(default_code, std::string::npos);
  ASSERT_NE(default_enabled, std::string::npos);
  ASSERT_NE(default_end, std::string::npos);
  EXPECT_LT(default_label, default_code);
  EXPECT_LT(default_code, default_enabled);
  EXPECT_LT(default_enabled, default_end);
}

TEST(WebUiDesign, OfflineConversionKeepsNativeJobApiIsolated) {
  // The page component and its path picker.
  const auto page =
    read_source(web_root / "OfflineConversionPage.vue") + read_source(web_root / "OfflinePathPicker.vue");
  const auto api = read_source(web_root / "offline-sbs-api.js");
  const auto shared_api = read_source(web_root / "api.js");
  const auto navbar = read_source(web_root / "Navbar.vue");
  const auto vite = read_source(fs::path(SUNSHINE_SOURCE_DIR) / "vite.config.js");
  // The route table and server are in confighttp.cpp; the Convert Video handlers in their own file.
  const auto http = read_source(fs::path(SUNSHINE_SOURCE_DIR) / "src/confighttp.cpp");
  const auto offline_http =
    read_source(fs::path(SUNSHINE_SOURCE_DIR) / "src/confighttp_offline_sbs.cpp");
  const auto http_guards = read_source(fs::path(SUNSHINE_SOURCE_DIR) / "src/confighttp_common.cpp");
  const auto jobs =
    read_source(fs::path(SUNSHINE_SOURCE_DIR) / "src/offline_sbs_job.cpp") +
    read_source(fs::path(SUNSHINE_SOURCE_DIR) / "src/offline_sbs_job_files.cpp") +
    read_source(fs::path(SUNSHINE_SOURCE_DIR) / "src/offline_sbs_job_worker.cpp");

  EXPECT_NE(page.find("v-model.trim=\"form.inputPath\""), std::string::npos);
  EXPECT_NE(page.find("v-model.trim=\"form.outputName\""), std::string::npos);
  EXPECT_NE(find_shown_attribute(page, "aria-label", "Browse for an input video"), std::string::npos);
  EXPECT_NE(page.find("@click=\"openInputPicker\""), std::string::npos);
  EXPECT_NE(
    find_shown_attribute(page, "aria-label", "Choose the output video file name"),
    std::string::npos
  );
  EXPECT_NE(page.find("@click=\"openOutputPicker\""), std::string::npos);
  EXPECT_NE(find_shown(page, "Output folder (same as input)"), std::string::npos);
  EXPECT_NE(page.find("inputDirectory()"), std::string::npos);
  EXPECT_NE(page.find("'form.inputPath'(inputPath)"), std::string::npos);
  EXPECT_NE(page.find("suggestOutputName(inputPath)"), std::string::npos);
  EXPECT_NE(page.find("lastAutoOutputName"), std::string::npos);
  EXPECT_NE(page.find("outputNameUserEdited"), std::string::npos);
  EXPECT_NE(
    page.find("current === this.lastAutoOutputName"),
    std::string::npos
  );
  EXPECT_NE(
    page.find("await this.navigatePicker(this.inputDirectory)"),
    std::string::npos
  );
  EXPECT_EQ(
    page.find("await this.navigatePicker(this.outputRoot)"),
    std::string::npos
  );
  EXPECT_NE(page.find("class=\"offline-path-picker\""), std::string::npos);
  EXPECT_NE(page.find("browseOfflineSbsFiles"), std::string::npos);
  EXPECT_NE(page.find("[^\\x2F\\x5C]+"), std::string::npos);
  EXPECT_NE(page.find("[mM][kK][vV]"), std::string::npos);
  EXPECT_NE(page.find("pickerFocusedIndex"), std::string::npos);
  EXPECT_NE(page.find("role=\"group\""), std::string::npos);
  EXPECT_EQ(page.find("role=\"listbox\""), std::string::npos);
  EXPECT_NE(
    page.find("pickerMode === 'input' && !pickerCanConfirm"),
    std::string::npos
  );
  EXPECT_NE(page.find("startDisabledReason"), std::string::npos);
  EXPECT_NE(
    page.find(":disabled=\"Boolean(startDisabledReason)\""),
    std::string::npos
  );
  EXPECT_NE(page.find("v-model=\"form.operation\""), std::string::npos);
  EXPECT_NE(page.find("value=\"convert\""), std::string::npos);
  EXPECT_NE(page.find("value=\"evaluate\""), std::string::npos);
  EXPECT_NE(find_shown(page, "Analyze only"), std::string::npos);
  EXPECT_NE(
    page.find("if (this.form.operation === 'convert')"),
    std::string::npos
  );
  EXPECT_NE(page.find("request.output_name ="), std::string::npos);
  EXPECT_NE(page.find("const operation = settings.operation"), std::string::npos);
  EXPECT_NE(find_shown(page, "one non-empty regular video file"), std::string::npos);
  EXPECT_EQ(find_shown(page, "numbered frame directory"), std::string::npos);
  EXPECT_NE(page.find("v-for=\"option in codecOptions\""), std::string::npos);
  EXPECT_NE(page.find(":value=\"option.codec\""), std::string::npos);
  EXPECT_NE(page.find("codec: 'hevc_nvenc',"), std::string::npos);
  EXPECT_NE(page.find("label: 'H.265 / HEVC',"), std::string::npos);
  EXPECT_NE(page.find("codec: 'av1_nvenc',"), std::string::npos);
  EXPECT_NE(page.find("label: 'AV1',"), std::string::npos);
  EXPECT_NE(page.find("<strong>{{ option.label }}</strong>"), std::string::npos);
  EXPECT_NE(
    find_shown(page, "Static HDR uses 10-bit output; SDR uses 8-bit output."),
    std::string::npos
  );
  EXPECT_EQ(page.find("scene_cache_max_bytes"), std::string::npos);
  EXPECT_EQ(page.find("cache_budget_policy"), std::string::npos);
  EXPECT_NE(page.find("operation: this.form.operation"), std::string::npos);
  EXPECT_NE(find_shown(page, "same causal Host SBS estimator"), std::string::npos);
  EXPECT_NE(find_shown(page, "as fast as the decoder, GPU, and encoder permit"), std::string::npos);
  EXPECT_EQ(find_shown(page, "lookahead"), std::string::npos);
  EXPECT_NE(page.find("@click=\"cancelJob(selectedJob)\""), std::string::npos);
  EXPECT_NE(page.find("v-if=\"isClearable(selectedJob)\""), std::string::npos);
  EXPECT_NE(page.find("@click=\"clearJob(selectedJob)\""), std::string::npos);
  EXPECT_NE(find_shown(page, "Clear job"), std::string::npos);
  EXPECT_NE(find_shown(page, "The converted video will be kept."), std::string::npos);
  EXPECT_NE(
    page.find("this.jobs.find(job => this.isActive(job)) || this.jobs[0]"),
    std::string::npos
  );
  EXPECT_NE(
    page.find("error instanceof ApiError && error.status === 404"),
    std::string::npos
  );
  EXPECT_NE(find_shown(page, "Interrupted — not resumable in version 1"), std::string::npos);
  EXPECT_NE(page.find("@click=\"restartJob(selectedJob)\""), std::string::npos);
  EXPECT_NE(find_shown(page, "Windows and NVIDIA only"), std::string::npos);
  EXPECT_NE(find_shown(page, "Static HDR is supported"), std::string::npos);
  EXPECT_NE(find_shown(page, "Dolby Vision and dynamic"), std::string::npos);
  EXPECT_NE(page.find("'publishing'"), std::string::npos);
  EXPECT_NE(
    find_shown(page, "live stream before starting an offline job"),
    std::string::npos
  );
  EXPECT_NE(find_shown(page, "built-in job manager"), std::string::npos);
  EXPECT_EQ(find_shown(page, "native service"), std::string::npos);
  EXPECT_EQ(find_shown(api, "job service"), std::string::npos);

  // HTTP details belong to one browser boundary, not the page component.
  EXPECT_EQ(page.find("fetch("), std::string::npos);
  EXPECT_NE(api.find("OFFLINE_SBS_JOBS_URL = './api/offline-sbs/jobs'"), std::string::npos);
  EXPECT_NE(
    api.find("OFFLINE_SBS_BROWSE_URL = './api/offline-sbs/browse'"),
    std::string::npos
  );
  EXPECT_NE(api.find("from './api.js'"), std::string::npos);
  EXPECT_NE(shared_api.find("credentials: 'include'"), std::string::npos);
  EXPECT_NE(api.find("browseOfflineSbsFiles"), std::string::npos);
  EXPECT_NE(api.find("method: 'POST'"), std::string::npos);
  EXPECT_NE(api.find("body: { path, type }"), std::string::npos);
  EXPECT_NE(api.find("createOfflineSbsJob"), std::string::npos);
  EXPECT_NE(api.find("cancelOfflineSbsJob"), std::string::npos);
  EXPECT_NE(api.find("clearOfflineSbsJob"), std::string::npos);
  EXPECT_NE(api.find("method: 'DELETE'"), std::string::npos);
  EXPECT_EQ(api.find("scene-audit"), std::string::npos);
  EXPECT_NE(api.find("getOfflineSbsOverview"), std::string::npos);
  EXPECT_NE(api.find("getOfflineSbsJob"), std::string::npos);
  EXPECT_NE(
    api.find("`${OFFLINE_SBS_JOBS_URL}/${requireJobId(jobId)}`"),
    std::string::npos
  );
  EXPECT_EQ(page.find("getOfflineSbsJob"), std::string::npos);
  EXPECT_NE(page.find("if (controller.signal.aborted) return"), std::string::npos);
  EXPECT_NE(page.find("overviewAbortController?.abort()"), std::string::npos);
  EXPECT_NE(
    page.find("if (this.disposed || (silent && this.refreshing)) return"),
    std::string::npos
  );
  EXPECT_NE(page.find("capabilities?.codecs"), std::string::npos);
  EXPECT_NE(page.find("live_stream_active"), std::string::npos);
  EXPECT_NE(page.find(":disabled=\"!option.available\""), std::string::npos);
  EXPECT_NE(find_shown(page, "End the current stream before starting"), std::string::npos);
  EXPECT_NE(find_shown(page, "Live updates are delayed"), std::string::npos);
  EXPECT_NE(page.find("this.pollWarning = message"), std::string::npos);
  EXPECT_NE(find_shown(page, "retrying automatically"), std::string::npos);
  EXPECT_NE(
    page.find(":aria-label=\"jobProgressLabel(selectedJob)\""),
    std::string::npos
  );
  EXPECT_NE(find_shown(page, "Offline analysis progress"), std::string::npos);
  EXPECT_NE(
    page.find("aria-describedby=\"offlineInputPathHelp\""),
    std::string::npos
  );
  EXPECT_NE(
    page.find("aria-describedby=\"offlineOutputNameHelp\""),
    std::string::npos
  );
  EXPECT_EQ(api.find("/resume"), std::string::npos);
  EXPECT_NE(http.find("/api/offline-sbs/browse$"), std::string::npos);
  EXPECT_NE(
    http.find("server.resource[\"^/api/offline-sbs/browse$\"][\"POST\"]"),
    std::string::npos
  );
  const auto browse_handler = offline_http.find("void browseOfflineSbsFilesystem");
  const auto list_handler = offline_http.find("void listOfflineSbsJobs", browse_handler);
  ASSERT_NE(browse_handler, std::string::npos);
  ASSERT_NE(list_handler, std::string::npos);
  const auto browse_handler_source =
    offline_http.substr(browse_handler, list_handler - browse_handler);
  EXPECT_NE(
    http.find("guarded(access_e::api, browseOfflineSbsFilesystem)"),
    std::string::npos
  );
  EXPECT_NE(
    browse_handler_source.find("net::from_address(address) != net::PC"),
    std::string::npos
  );
  EXPECT_NE(
    browse_handler_source.find("offline_sbs::browse(browse)"),
    std::string::npos
  );
  EXPECT_NE(
    jobs.find("max_browse_entries = 4096"),
    std::string::npos
  );
  EXPECT_NE(
    jobs.find("max_browse_response_bytes = 512ull * 1024ull"),
    std::string::npos
  );
  EXPECT_NE(
    jobs.find("run_bound_user_filesystem_action("),
    std::string::npos
  );
  EXPECT_EQ(http.find("scene-audit"), std::string::npos);
  EXPECT_EQ(offline_http.find("scene-audit"), std::string::npos);
  EXPECT_NE(offline_http.find("void clearOfflineSbsJob"), std::string::npos);
  EXPECT_NE(
    http.find(
      "server.resource[\"^/api/offline-sbs/jobs/([0-9A-Fa-f-]+)$\"][\"DELETE\"]"
    ),
    std::string::npos
  );
  EXPECT_NE(jobs.find("job_service_t::clear"), std::string::npos);
  EXPECT_NE(jobs.find("clear_terminal_record_locked"), std::string::npos);
  EXPECT_NE(
    jobs.find("contract size changed while it was being read"),
    std::string::npos
  );

  EXPECT_NE(navbar.find("href: './offline-conversion'"), std::string::npos);
  EXPECT_NE(
    vite.find("offlineConversion: resolve(assetsSrcPath, 'offline-conversion.html')"),
    std::string::npos
  );

  // The page and APIs follow the normal Web UI authentication policy, including the trusted-local
  // behavior. The POST body has both an endpoint-specific limit and a bounded server stream buffer
  // for requests without a trustworthy Content-Length.
  EXPECT_NE(
    http.find("guarded(access_e::page, getOfflineConversionPage)"),
    std::string::npos
  );
  EXPECT_NE(
    http.find("authenticate(response, request, access == access_e::page)"),
    std::string::npos
  );
  for (const auto *source : {&http, &offline_http, &http_guards}) {
    EXPECT_EQ(source->find("authenticateOfflineSbs"), std::string::npos);
  }
  EXPECT_NE(
    offline_http.find("!validateOfflineSbsRequestSize(response, request)"),
    std::string::npos
  );
  EXPECT_NE(
    http.find(
      "server.config.max_request_streambuf_size = WEB_UI_REQUEST_STREAM_MAX_BYTES"
    ),
    std::string::npos
  );
  EXPECT_NE(
    http.find("including on a keep-alive connection"),
    std::string::npos
  );
  EXPECT_NE(
    http.find("server.config.request_content_length_limit"),
    std::string::npos
  );
}
