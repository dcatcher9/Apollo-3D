/**
 * @file src/apps_store.cpp
 * @brief Definitions for reading, validating and migrating the app library in apps.json.
 */
// standard includes
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

// lib includes
#include <boost/algorithm/string.hpp>
#include <boost/crc.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/sha.h>

// local includes
#include "apps_store.h"
#include "config.h"
#include "crypto.h"
#include "file_handler.h"
#include "logging.h"
#include "process.h"
#include "uuid.h"

#define DEFAULT_APP_IMAGE_PATH SUNSHINE_ASSETS_DIR "/box.png"

namespace proc {
  using namespace std::literals;

  std::string_view::iterator find_match(std::string_view::iterator begin, std::string_view::iterator end) {
    int stack = 0;

    for (; begin != end; ++begin) {
      switch (*begin) {
        case '(':
          ++stack;
          break;
        case ')':
          --stack;
      }
      if (stack == 0) {
        return begin;
      }
    }

    throw std::out_of_range("Missing closing bracket \')\'");
  }

  static std::string parse_env_val(auto &env, const std::string_view &val_raw) {
    auto pos = std::begin(val_raw);
    auto dollar = std::find(pos, std::end(val_raw), '$');

    std::stringstream ss;

    while (dollar != std::end(val_raw)) {
      auto next = dollar + 1;
      if (next != std::end(val_raw)) {
        switch (*next) {
          case '(':
            {
              ss.write(pos, (dollar - pos));
              auto var_begin = next + 1;
              auto var_end = find_match(next, std::end(val_raw));
              auto var_name = std::string {var_begin, var_end};

              // Windows treats environment variable names in a case-insensitive manner,
              // so we look for a case-insensitive match here. This is critical for
              // correctly appending to PATH on Windows.
              auto itr = std::find_if(env.cbegin(), env.cend(), [&](const auto &e) {
                return boost::iequals(e.get_name(), var_name);
              });
              if (itr != env.cend()) {
                // Use an existing case-insensitive match
                var_name = itr->get_name();
              }

              ss << env[var_name].to_string();

              pos = var_end + 1;
              next = var_end;

              break;
            }
          case '$':
            ss.write(pos, (next - pos));
            pos = next + 1;
            ++next;
            break;
        }

        dollar = std::find(next, std::end(val_raw), '$');
      } else {
        dollar = next;
      }
    }

    ss.write(pos, (dollar - pos));

    return ss.str();
  }

  std::string validate_app_image_path(std::string app_image_path) {
    if (app_image_path.empty()) {
      return DEFAULT_APP_IMAGE_PATH;
    }

    // A name the filesystem library cannot convert, such as one that is not UTF-8, is an image that cannot be found
    std::filesystem::path image_path;
    try {
      image_path = std::filesystem::path(app_image_path);
    } catch (const std::filesystem::filesystem_error &) {
      BOOST_LOG(warning) << "Couldn't find app image at path ["sv << app_image_path << ']';
      return DEFAULT_APP_IMAGE_PATH;
    }

    // get the image extension and convert it to lowercase
    auto image_extension = image_path.extension().string();
    boost::to_lower(image_extension);

    // return the default box image if extension is not "png"
    if (image_extension != ".png") {
      return DEFAULT_APP_IMAGE_PATH;
    }

    // check if image is in assets directory; an error checking a path counts as a missing image
    std::error_code code;
    auto full_image_path = std::filesystem::path(SUNSHINE_ASSETS_DIR) / image_path;
    if (std::filesystem::exists(full_image_path, code)) {
      return full_image_path.string();
    } else if (app_image_path == "./assets/steam.png") {
      // handle old default steam image definition
      return SUNSHINE_ASSETS_DIR "/steam.png";
    }

    // check if specified image exists
    if (!std::filesystem::exists(image_path, code)) {
      // return default box image if image does not exist
      BOOST_LOG(warning) << "Couldn't find app image at path ["sv << app_image_path << ']';
      return DEFAULT_APP_IMAGE_PATH;
    }

    // image is a png, and not in assets directory
    // return only "content-type" http header compatible image type
    return app_image_path;
  }

  std::optional<std::string> calculate_sha256(const std::string &filename) {
    crypto::md_ctx_t ctx {EVP_MD_CTX_create()};
    if (!ctx) {
      return std::nullopt;
    }

    if (!EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr)) {
      return std::nullopt;
    }

    // Read file and update calculated SHA
    char buf[1024 * 16];
    std::ifstream file(filename, std::ifstream::binary);
    while (file.good()) {
      file.read(buf, sizeof(buf));
      if (!EVP_DigestUpdate(ctx.get(), buf, file.gcount())) {
        return std::nullopt;
      }
    }
    file.close();

    unsigned char result[SHA256_DIGEST_LENGTH];
    if (!EVP_DigestFinal_ex(ctx.get(), result, nullptr)) {
      return std::nullopt;
    }

    // Transform byte-array to string
    std::stringstream ss;
    ss << std::hex << std::setfill('0');
    for (const auto &byte : result) {
      ss << std::setw(2) << (int) byte;
    }
    return ss.str();
  }

  std::tuple<std::string, std::string> calculate_app_id(const std::string &app_name, std::string app_image_path, int index) {
    // Generate id by hashing name with image data if present
    boost::crc_32_type result;
    result.process_bytes(app_name.data(), app_name.size());
    auto file_path = validate_app_image_path(std::move(app_image_path));
    if (file_path != DEFAULT_APP_IMAGE_PATH) {
      auto file_hash = calculate_sha256(file_path);
      // Fall back to hashing the validated path if the image digest is unavailable.
      const auto &image_material = file_hash ? file_hash.value() : file_path;
      result.process_bytes(image_material.data(), image_material.size());
    }

    // CRC32 then truncate to signed 32-bit range due to client limitations
    auto id_no_index = std::to_string(abs((int32_t) result.checksum()));

    // Keep the original locale-sensitive index formatting without copying or rehashing the prefix.
    std::stringstream index_stream;
    index_stream << index;
    const auto index_text = index_stream.str();
    result.process_bytes(index_text.data(), index_text.size());
    auto id_with_index = std::to_string(abs((int32_t) result.checksum()));

    return std::make_tuple(id_no_index, id_with_index);
  }

  /**
   * @brief Migrate the applications stored in the file tree by merging in a new app.
   *
   * This function updates the application entries in *fileTree_p* using the data in *inputTree_p*.
   * If an app with the same UUID as the new app is found, it is replaced.
   * Additionally, empty keys (such as "prep-cmd" or "detached") and keys no longer needed ("launching", "index")
   * are removed from the input.
   *
   * @param fileTree_p Pointer to the JSON object representing the file tree.
   * @param inputTree_p Pointer to the JSON object representing the new app.
   */
  void migrate_apps(nlohmann::json *fileTree_p, nlohmann::json *inputTree_p) {
    std::string new_app_uuid;

    if (inputTree_p) {
      // If the input contains a non-empty "uuid", use it; otherwise generate one.
      if (inputTree_p->contains("uuid") && !(*inputTree_p)["uuid"].get<std::string>().empty()) {
        new_app_uuid = (*inputTree_p)["uuid"].get<std::string>();
      } else {
        new_app_uuid = uuid_util::uuid_t::generate().string();
        (*inputTree_p)["uuid"] = new_app_uuid;
      }

      // Remove "prep-cmd" if empty.
      if (inputTree_p->contains("prep-cmd") && (*inputTree_p)["prep-cmd"].empty()) {
        inputTree_p->erase("prep-cmd");
      }

      // Remove "detached" if empty.
      if (inputTree_p->contains("detached") && (*inputTree_p)["detached"].empty()) {
        inputTree_p->erase("detached");
      }

      // Remove keys that are no longer needed.
      inputTree_p->erase("launching");
      inputTree_p->erase("index");
    }

    // Get the current apps array; if it doesn't exist, create one.
    nlohmann::json newApps = nlohmann::json::array();
    if (fileTree_p->contains("apps") && (*fileTree_p)["apps"].is_array()) {
      for (auto &app : (*fileTree_p)["apps"]) {
        // If an app with the same UUID as the new app is found, replace it.
        if (!new_app_uuid.empty() && app.at("uuid").get<std::string>() == new_app_uuid) {
          newApps.push_back(*inputTree_p);
          new_app_uuid.clear();
        } else {
          newApps.push_back(std::move(app));
        }
      }
    }
    // If the new app's UUID has not been merged yet, add it.
    if (!new_app_uuid.empty() && inputTree_p) {
      newApps.push_back(*inputTree_p);
    }
    (*fileTree_p)["apps"] = std::move(newApps);
  }

  static void parse_apps(const nlohmann::json &tree, auto &this_env, std::set<std::string> &ids,
                         std::vector<ctx_t> *apps, int &i, bool strict) {
    std::set<std::string> uuids;
    if (strict && tree.contains("env") && !tree["env"].is_object()) {
      throw std::invalid_argument("Expected an environment object");
    }
    if (tree.contains("env") && tree["env"].is_object()) {
      for (auto &item : tree["env"].items()) {
        this_env[item.key()] = parse_env_val(this_env, item.value().get<std::string>());
      }
    }

    // Ensure the "apps" array exists.
    if (!tree.contains("apps") || !tree["apps"].is_array()) {
      if (strict) {
        throw std::invalid_argument("Expected an apps array");
      }
      BOOST_LOG(warning) << "No apps were defined in apps.json!!!"sv;
      return;
    }

    // Iterate over each application in the "apps" array.
    for (auto &app_node : tree["apps"]) {
      proc::ctx_t ctx;
      ctx.idx = std::to_string(i);
      ctx.uuid = app_node.at("uuid");
      if (strict) {
        if (ctx.uuid.empty() || !uuids.insert(ctx.uuid).second) {
          throw std::invalid_argument("Missing or duplicate app UUID");
        }
        for (const auto *field : {"prep-cmd", "detached"}) {
          if (app_node.contains(field) && !app_node[field].is_array()) {
            throw std::invalid_argument(std::string(field) + " must be an array");
          }
        }
      }

      // Build the list of preparation commands.
      std::vector<proc::cmd_t> prep_cmds;
      bool exclude_global_prep = app_node.value("exclude-global-prep-cmd", false);
      if (!exclude_global_prep) {
        prep_cmds.reserve(config::sunshine.prep_cmds.size());
        for (auto &prep_cmd : config::sunshine.prep_cmds) {
          auto do_cmd = parse_env_val(this_env, prep_cmd.do_cmd);
          auto undo_cmd = parse_env_val(this_env, prep_cmd.undo_cmd);
          prep_cmds.emplace_back(
            std::move(do_cmd),
            std::move(undo_cmd),
            std::move(prep_cmd.elevated)
          );
        }
      }
      if (app_node.contains("prep-cmd") && app_node["prep-cmd"].is_array()) {
        for (auto &prep_node : app_node["prep-cmd"]) {
          std::string do_cmd = parse_env_val(this_env, prep_node.value("do", ""));
          std::string undo_cmd = parse_env_val(this_env, prep_node.value("undo", ""));
          bool elevated = prep_node.value("elevated", false);
          prep_cmds.emplace_back(
            std::move(do_cmd),
            std::move(undo_cmd),
            std::move(elevated)
          );
        }
      }

      // Build the list of detached commands.
      std::vector<std::string> detached;
      if (app_node.contains("detached") && app_node["detached"].is_array()) {
        for (auto &detached_val : app_node["detached"]) {
          detached.emplace_back(parse_env_val(this_env, detached_val.get<std::string>()));
        }
      }

      // Process other fields.
      if (app_node.contains("output")) {
        ctx.output = parse_env_val(this_env, app_node.value("output", ""));
      }
      std::string name = parse_env_val(this_env, app_node.value("name", ""));
      if (app_node.contains("cmd")) {
        ctx.cmd = parse_env_val(this_env, app_node.value("cmd", ""));
      }
      if (app_node.contains("working-dir")) {
        ctx.working_dir = parse_env_val(this_env, app_node.value("working-dir", ""));
        // The working directory, unlike the command itself, should not be quoted.
        boost::erase_all(ctx.working_dir, "\"");
        ctx.working_dir += '\\';
      }
      if (app_node.contains("image-path")) {
        ctx.image_path = parse_env_val(this_env, app_node.value("image-path", ""));
      }

      ctx.elevated = app_node.value("elevated", false);
      ctx.auto_detach = app_node.value("auto-detach", true);
      ctx.wait_all = app_node.value("wait-all", true);
      ctx.exit_timeout = std::chrono::seconds {app_node.value("exit-timeout", 5)};
      // Validation has read every field. Hash each cover only during the actual reload.
      if (!apps) {
        continue;
      }
      auto possible_ids = calculate_app_id(name, ctx.image_path, i++);
      if (ids.count(std::get<0>(possible_ids)) == 0) {
        ctx.id = std::get<0>(possible_ids);
      } else {
        ctx.id = std::get<1>(possible_ids);
      }
      ids.insert(ctx.id);

      ctx.name = std::move(name);
      ctx.prep_cmds = std::move(prep_cmds);
      ctx.detached = std::move(detached);

      apps->emplace_back(std::move(ctx));
    }
  }

  void validate_apps(const nlohmann::json &tree) {
    // Never mutate the host environment or create a process owner during preflight.
    boost::process::v1::environment env = boost::this_process::environment();
    std::set<std::string> ids;
    int index = 0;
    parse_apps(tree, env, ids, nullptr, index, true);
  }

  std::optional<proc::proc_t> parse(const std::string &file_name, bool strict) {
    // Prepare environment variables.
    auto this_env = boost::this_process::environment();

    std::set<std::string> ids;
    std::vector<proc::ctx_t> apps;
    int i = 0;

    size_t fail_count = 0;
    do {
      // Read the JSON file into a tree.
      nlohmann::json tree;
      try {
        std::string content = file_handler::read_file(file_name.c_str());
        tree = nlohmann::json::parse(content);
      } catch (const std::exception &e) {
        BOOST_LOG(warning) << "Couldn't read apps.json properly! Apps will not be loaded."sv;
        fail_count = 1;
        break;
      }

      try {
        parse_apps(tree, this_env, ids, &apps, i, strict);
      } catch (std::exception &e) {
        BOOST_LOG(error) << "Invalid apps.json v2 configuration: "sv << e.what();
        fail_count = 1;
      }

    } while (false);

    if (fail_count > 0 && strict) {
      return std::nullopt;
    }
    if (fail_count > 0) {
      BOOST_LOG(warning) << "No applications configured, adding fallback Desktop entry.";
      proc::ctx_t ctx;
      ctx.idx = std::to_string(i);
      ctx.uuid = FALLBACK_DESKTOP_UUID;  // Placeholder UUID
      ctx.name = "Desktop (fallback)";
      ctx.image_path = parse_env_val(this_env, "desktop-alt.png");
      ctx.elevated = false;
      ctx.auto_detach = true;
      ctx.wait_all = false;  // Desktop doesn't have a specific command to wait for
      ctx.exit_timeout = 5s;

      // Calculate unique ID
      auto possible_ids = calculate_app_id(ctx.name, ctx.image_path, i++);
      if (ids.count(std::get<0>(possible_ids)) == 0) {
        // Avoid using index to generate id if possible
        ctx.id = std::get<0>(possible_ids);
      } else {
        // Fallback to include index on collision
        ctx.id = std::get<1>(possible_ids);
      }
      ids.insert(ctx.id);

      apps.emplace_back(std::move(ctx));
    }

    // Keep a command-free Virtual Display launch target available whenever SudoVDA is ready.
    // It is generated by Apollo rather than stored in apps.json, so a fresh installation and an
    // existing user configuration expose the same private-desktop entry. The dedicated internal
    // flag keeps this behavior without restoring the retired general per-app virtual-display key.
    if (vDisplayDriverStatus == VDISPLAY::DRIVER_STATUS::OK) {
      proc::ctx_t ctx;
      ctx.idx = std::to_string(i);
      ctx.uuid = VIRTUAL_DISPLAY_UUID;
      ctx.name = "Virtual Display";
      ctx.image_path = parse_env_val(this_env, "virtual_desktop.png");
      ctx.elevated = false;
      ctx.auto_detach = true;
      ctx.wait_all = false;
      ctx.synthetic_virtual_display = true;
      ctx.exit_timeout = 5s;

      const auto possible_ids = calculate_app_id(ctx.name, ctx.image_path, i++);
      ctx.id = ids.contains(std::get<0>(possible_ids)) ?
                 std::get<1>(possible_ids) :
                 std::get<0>(possible_ids);
      ids.insert(ctx.id);
      apps.emplace_back(std::move(ctx));
    }

    return proc::proc_t {
      std::move(this_env),
      std::move(apps)
    };
  }
}  // namespace proc
