/**
 * @file src/confighttp_apps.cpp
 * @brief Web UI routes for the app library and its cover images.
 */
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

// standard includes
#include <algorithm>
#include <atomic>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

// lib includes
#include <nlohmann/json.hpp>
#include <Simple-Web-Server/crypto.hpp>

// local includes
#include "apps_store.h"
#include "config.h"
#include "confighttp.h"
#include "confighttp_common.h"
#include "confighttp_routes.h"
#include "file_handler.h"
#include "httpcommon.h"
#include "logging.h"
#include "nvhttp.h"
#include "platform/common.h"
#include "process.h"
#include "platform/windows/atomic_file.h"

using namespace std::literals;

namespace confighttp {
  // Serialize the entire read-modify-write operation across host processes. Never
  // hold the document lock while waiting for session teardown or the display driver.
  static nlohmann::json update_apps(auto edit) {
    {
      const file_handler::document_lock lock(config::stream.file_apps);
      auto tree = nlohmann::json::parse(file_handler::read_file(config::stream.file_apps.c_str()));
      if (!tree.is_object() || (tree.contains("apps") && !tree.at("apps").is_array())) {
        throw std::invalid_argument("Invalid apps file. Repair the apps array before editing.");
      }
      if (!tree.contains("apps")) {
        tree["apps"] = nlohmann::json::array();
      }
      edit(tree);
      proc::validate_apps(tree);
      if (!file_handler::replace_contents(config::stream.file_apps, tree.dump(4))) {
        throw std::runtime_error("Could not save the apps file");
      }
    }
    // Replacement has committed. A reload failure must not invite a duplicate save.
    auto result = proc::refresh_result_e::failed;
    try {
      result = nvhttp::reload_apps(config::stream.file_apps);
    } catch (const std::exception &e) {
      BOOST_LOG(error) << "Could not activate saved apps: "sv << e.what();
    }
    const bool applied = result == proc::refresh_result_e::applied;
    const bool deferred = result == proc::refresh_result_e::deferred;
    return {{"saved", true}, {"status", applied}, {"reload", applied ? "applied" : deferred ? "deferred" : "failed"}};
  }

  /**
   * @brief Get the list of available applications.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/apps| GET| null}
   */
  void getApps(resp_https_t response, req_https_t request) {
    try {
      std::string content = file_handler::read_file(config::stream.file_apps.c_str());
      nlohmann::json file_tree = nlohmann::json::parse(content);

      // Runtime-generated launch targets are deliberately not persisted in apps.json. Expose
      // them separately so the Library can show them without allowing an edit, delete, or
      // reorder operation to create a duplicate persisted entry.
      file_tree["builtin_apps"] = nlohmann::json::array();
      for (const auto &app : proc::proc.get_app_list()) {
        if (!app.synthetic_virtual_display) {
          continue;
        }

        file_tree["builtin_apps"].push_back({
          {"uuid", app.uuid},
          {"name", app.name},
          {"image-path", app.image_path},
          {"virtual-display", true}
        });
      }

      file_tree["current_app"] = proc::proc.get_running_app_uuid();
      file_tree["host_uuid"] = http::unique_id;
      file_tree["host_name"] = config::nvhttp.sunshine_name;

      send_response(response, file_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "GetApps: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Save an application. To save a new application the UUID must be empty.
   *        To update an existing application, you must provide the current UUID of the application.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * The body for the post request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "name": "Application Name",
   *   "output": "Log Output Path",
   *   "cmd": "Command to run the application",
   *   "exclude-global-prep-cmd": false,
   *   "elevated": false,
   *   "auto-detach": true,
   *   "wait-all": true,
   *   "exit-timeout": 5,
   *   "prep-cmd": [
   *     {
   *       "do": "Command to prepare",
   *       "undo": "Command to undo preparation",
   *       "elevated": false
   *     }
   *   ],
   *   "detached": [
   *     "Detached command"
   *   ],
   *   "image-path": "Full path to the application image. Must be a png file.",
   *   "uuid": "aaaa-bbbb"
   * }
   * @endcode
   *
   * @api_examples{/api/apps| POST| {"name":"Hello, World!","uuid": "aaaa-bbbb"}}
   */
  void saveApp(resp_https_t response, req_https_t request) {
    BOOST_LOG(info) << config::stream.file_apps;
    try {
      auto input = nlohmann::json::parse(request->content);
      send_response(response, update_apps([&](nlohmann::json &tree) {
        proc::migrate_apps(&tree, &input);
      }));
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "SaveApp: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Close the currently running application.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/apps/close| POST| null}
   */
  void closeApp(resp_https_t response, req_https_t request) {
    nvhttp::terminate_active_session();
    nlohmann::json output_tree;
    output_tree["status"] = true;
    send_response(response, output_tree);
  }

  nlohmann::json reorder_app_list(nlohmann::json original_apps_list, const nlohmann::json &order_uuids) {
    if (order_uuids.empty()) {
      return original_apps_list;
    }
    // Index in reverse so repeated requests consume duplicates in file order.
    std::unordered_map<std::string, std::vector<std::size_t>> positions;
    positions.reserve(original_apps_list.size());
    for (auto i = original_apps_list.size(); i > 0; --i) {
      const auto &app = original_apps_list[i - 1];
      const auto uuid = app.find("uuid");
      if (uuid != app.end() && uuid->is_string()) {
        positions[uuid->get_ref<const std::string &>()].push_back(i - 1);
      }
    }
    auto reordered_apps_list = nlohmann::json::array();
    reordered_apps_list.get_ref<nlohmann::json::array_t &>().reserve(original_apps_list.size());
    std::vector<bool> item_moved(original_apps_list.size(), false);
    for (const auto &uuid : order_uuids) {
      if (!uuid.is_string()) {
        continue;
      }
      const auto found = positions.find(uuid.get_ref<const std::string &>());
      if (found == positions.end() || found->second.empty()) {
        continue;
      }
      const auto index = found->second.back();
      found->second.pop_back();
      reordered_apps_list.push_back(std::move(original_apps_list[index]));
      item_moved[index] = true;
    }

    // Preserve the original order and data of every unspecified or malformed entry.
    for (size_t i = 0; i < original_apps_list.size(); ++i) {
      if (!item_moved[i]) {
        reordered_apps_list.push_back(std::move(original_apps_list[i]));
      }
    }
    return reordered_apps_list;
  }

  /**
   * @brief Reorder applications.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/apps/reorder| POST| {"order": ["aaaa-bbbb", "cccc-dddd"]}}
   */
  void reorderApps(resp_https_t response, req_https_t request) {
    try {
      const auto input = nlohmann::json::parse(request->content);
      if (!input.contains("order") || !input.at("order").is_array()) {
        throw std::invalid_argument("Missing or invalid 'order' array in request body");
      }
      send_response(response, update_apps([&](nlohmann::json &tree) {
        auto &apps = tree.at("apps");
        apps = reorder_app_list(std::move(apps), input.at("order"));
      }));
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "ReorderApps: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Delete an application.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/apps/delete | POST| { uuid: 'aaaa-bbbb' }}
   */
  void deleteApp(resp_https_t response, req_https_t request) {
    try {
      const auto input = nlohmann::json::parse(request->content);
      const auto uuid = input.at("uuid").get<std::string>();
      if (uuid.empty()) {
        throw std::invalid_argument("An app UUID is required");
      }
      send_response(response, update_apps([&](nlohmann::json &tree) {
        auto &apps = tree.at("apps");
        const auto removed = std::remove_if(apps.begin(), apps.end(), [&](const auto &app) {
          return app.value("uuid", "") == uuid;
        });
        if (removed == apps.end()) {
          throw std::invalid_argument("This application is no longer in the library");
        }
        apps.erase(removed, apps.end());
      }));
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "DeleteApp: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  // Only the management thread replaces this worker. Join after that thread
  // exits, before destroying the server referenced by the shared response.
  static std::jthread cover_worker;
  static std::atomic_bool cover_busy {false};

  void drain_cover_worker() {
    cover_worker.request_stop();
    if (cover_worker.joinable()) cover_worker.join();
  }

  /**
   * @brief Upload a cover image.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/covers/upload| POST| {"key":"igdb_1234","url":"https://images.igdb.com/igdb/image/upload/t_cover_big_2x/abc123.png"}}
   */
  void uploadCover(resp_https_t response, req_https_t request) {
    try {
      nlohmann::json input_tree = nlohmann::json::parse(request->content);
      nlohmann::json output_tree;
      std::string key = input_tree.value("key", "");
      if (key.empty()) {
        bad_request(response, request, "Cover key is required");
        return;
      }
      std::string url = input_tree.value("url", "");
      const std::string coverdir = platf::appdata().string() + "/covers/";
      file_handler::make_directory(coverdir);
      const auto escaped = http::url_escape(key);
      if (escaped.empty()) throw std::runtime_error("Invalid cover key");
      std::string path = coverdir + escaped + ".png";
      if (!url.empty()) {
        if (http::url_get_host(url) != "images.igdb.com") {
          bad_request(response, request, "Only images.igdb.com is allowed");
          return;
        }
        // Only a download uses the one worker. A picture sent with the request is saved at once.
        if (cover_busy.load()) {
          bad_request(response, request, "Another cover download is still in progress");
          return;
        }
        cover_busy = true;
        try {
          cover_worker = std::jthread([response, request, url, path](std::stop_token stop) {
            try {
              if (http::download_file(url, path, CURL_SSLVERSION_TLSv1_2, stop)) {
                send_response(response, {{"status", true}, {"path", path}});
              } else if (!stop.stop_requested()) {
                bad_request(response, request, "Failed to download cover");
              }
            } catch (const std::exception &e) {
              BOOST_LOG(warning) << "Cover download failed: "sv << e.what();
              if (!stop.stop_requested()) bad_request(response, request, "Cover download failed");
            }
            cover_busy = false;
          });
        } catch (...) {
          cover_busy = false;
          throw;
        }
        return;
      } else {
        auto data = SimpleWeb::Crypto::Base64::decode(input_tree.value("data", ""));
        // Binary: a text-mode stream would write every 0x0A of the image as 0x0D 0x0A.
        if (data.empty() || !file_handler::replace_contents(path, data)) {
          bad_request(response, request, "Failed to save cover");
          return;
        }
      }
      output_tree["status"] = true;
      output_tree["path"] = path;
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "UploadCover: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }
}  // namespace confighttp
