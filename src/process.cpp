/**
 * @file src/process.cpp
 * @brief Definitions for the startup and shutdown of the apps started by a streaming Session.
 */
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

#include "process.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

#include <boost/algorithm/string.hpp>
#include <boost/crc.hpp>
#include <boost/filesystem.hpp>
#include <boost/program_options/parsers.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/token_functions.hpp>
#include <openssl/evp.h>
#include <openssl/sha.h>

#include "config.h"
#include "crypto.h"
#include "default_apps.h"
#include "display_device/session.h"
#include "file_handler.h"
#include "httpcommon.h"
#include "logging.h"
#include "platform/common.h"
#include "platform/run_command.h"
#include "stream.h"
#include "tray/system_tray.h"
#include "tray/tray_state.h"
#include "launch_splash/launch_splash.h"
#include "utility.h"
#include "src/sparxie/runtime.h"
#include "webhook/webhook.h"

#ifdef _WIN32
  // from_utf8() string conversion function
  #include "platform/windows/misc.h"
  // _SH constants for _wfsopen()
  #include <share.h>
  #define STB_IMAGE_IMPLEMENTATION
  #include "stb_image.h"
  #define STB_IMAGE_WRITE_IMPLEMENTATION
  #include "stb_image_write.h"
#endif

#define DEFAULT_APP_IMAGE_PATH SUNSHINE_ASSETS_DIR "/box.png"

namespace proc {
  using namespace std::literals;
  namespace pt = boost::property_tree;

  uint32_t
  calculate_crc32(const std::string &input);

  proc_t proc;

  class deinit_t: public platf::deinit_t {
  public:
    ~deinit_t() {
      // a destructor cannot let an exception out: terminate() waits for the undo commands and a failed wait throws, which ended the host in std::terminate at shutdown
      try {
        proc.terminate();
      }
      catch (const std::exception &e) {
        BOOST_LOG(error) << "Failed to terminate the running application during shutdown: "sv << e.what();
      }
      catch (...) {
        BOOST_LOG(error) << "Failed to terminate the running application during shutdown"sv;
      }
    }
  };

  std::unique_ptr<platf::deinit_t>
  init() {
    return std::make_unique<deinit_t>();
  }

  void
  terminate_process_group(boost::process::v1::child &proc, boost::process::v1::group &group, std::chrono::seconds exit_timeout) {
    if (group.valid() && platf::process_group_running((std::uintptr_t) group.native_handle())) {
      if (exit_timeout.count() > 0) {
        // Request processes in the group to exit gracefully
        if (platf::request_process_group_exit((std::uintptr_t) group.native_handle())) {
          // If the request was successful, wait for a little while for them to exit.
          BOOST_LOG(info) << "Successfully requested the app to exit. Waiting up to "sv << exit_timeout.count() << " seconds for it to close."sv;

          // group::wait_for() and similar functions are broken and deprecated, so we use a simple polling loop
          while (platf::process_group_running((std::uintptr_t) group.native_handle()) && (--exit_timeout).count() >= 0) {
            std::this_thread::sleep_for(1s);
          }

          if (exit_timeout.count() < 0) {
            BOOST_LOG(warning) << "App did not fully exit within the timeout. Terminating the app's remaining processes."sv;
          }
          else {
            BOOST_LOG(info) << "All app processes have successfully exited."sv;
          }
        }
        else {
          BOOST_LOG(info) << "App did not respond to a graceful termination request. Forcefully terminating the app's processes."sv;
        }
      }
      else {
        BOOST_LOG(info) << "No graceful exit timeout was specified for this app. Forcefully terminating the app's processes."sv;
      }

      // We always call terminate() even if we waited successfully for all processes above.
      // This ensures the process group state is consistent with the OS in boost.
      std::error_code ec;
      group.terminate(ec);
      group.detach();
    }

    if (proc.valid()) {
      // avoid zombie process
      proc.detach();
    }
  }

  // Convert the UTF-8 configuration path with the shared platform-aware helper
  // before passing it to Boost.Filesystem.
  boost::filesystem::path
  boost_path_from_utf8(std::string_view path) {
    const auto native_path = file_handler::path_from_utf8(path);
#ifdef _WIN32
    return boost::filesystem::path { native_path.wstring() };
#else
    return boost::filesystem::path { native_path.string() };
#endif
  }

  std::string
  boost_path_to_utf8(const boost::filesystem::path &path) {
#ifdef _WIN32
    return file_handler::path_to_utf8(std::filesystem::path { path.wstring() });
#else
    return file_handler::path_to_utf8(std::filesystem::path { path.string() });
#endif
  }

  boost::filesystem::path
  find_working_directory(const std::string &cmd, boost::process::v1::environment &env) {
    // Parse the raw command string into parts to get the actual command portion
    std::vector<std::string> parts;
    try {
#ifdef _WIN32
      parts = boost::program_options::split_winmain(cmd);
#else
      parts = boost::program_options::split_unix(cmd);
#endif
    }
    catch (boost::escaped_list_error &err) {
      BOOST_LOG(error) << "Boost failed to parse command ["sv << cmd << "] because " << err.what();
      return boost::filesystem::path();
    }
    if (parts.empty()) {
      BOOST_LOG(error) << "Unable to parse command: "sv << cmd;
      return boost::filesystem::path();
    }

    BOOST_LOG(debug) << "Parsed target ["sv << parts.at(0) << "] from command ["sv << cmd << ']';

    // If the target is a URL, don't parse any further here
    if (parts.at(0).find("://") != std::string::npos) {
      return boost::filesystem::path();
    }

    // If the cmd path is not an absolute path, resolve it using our PATH variable
    boost::filesystem::path cmd_path = boost_path_from_utf8(parts.at(0));
    if (!cmd_path.is_absolute()) {
      cmd_path = boost::process::v1::search_path(cmd_path);
      if (cmd_path.empty()) {
        BOOST_LOG(error) << "Unable to find executable ["sv << parts.at(0) << "]. Is it in your PATH?"sv;
        return boost::filesystem::path();
      }
    }

    BOOST_LOG(debug) << "Resolved target ["sv << parts.at(0) << "] to path ["sv << boost_path_to_utf8(cmd_path) << ']';

    // Now that we have a complete path, we can just use parent_path()
    return cmd_path.parent_path();
  }
  int
  proc_t::execute_if_idle(const ctx_t &app, std::shared_ptr<rtsp_stream::launch_session_t> launch_session, launch_origin_e origin) {
    std::lock_guard lifecycle(_lifecycle_mutex);
    if (running()) return 409;
    terminate();
    _app_id = util::from_view(app.id);
    _app = app;
    client_interface::record_session_start(_app.id);
    _app_prep_begin = std::begin(_app.prep_cmds);
    _app_prep_it = _app_prep_begin;
    // Apply per-app mouse mode
    platf::set_mouse_mode(_app.mouse_mode);
    // Apply the app override before the input session creates virtual pads.
    // The global Sunshine setting remains unchanged.
    platf::set_gamepad_mode(_app.gamepad_mode);
    // Add Stream-specific environment variables
    // These variables are dynamically set for each streaming session and will be passed
    // to the launched application. They should be preserved during refresh() if an app is running.
    // Note: Some variables like SUNSHINE_CLIENT_ID, SUNSHINE_CLIENT_UNIQUE_ID, SUNSHINE_CLIENT_USE_VDD,
    // and SUNSHINE_CLIENT_CERT_UUID are set in launch_session->env (in nvhttp.cpp) but not here,
    // as they are used for different purposes (e.g., display device session management).
    _env["SUNSHINE_APP_ID"] = std::to_string(_app_id);
    _env["SUNSHINE_APP_NAME"] = _app.name;
    _env["SUNSHINE_CLIENT_NAME"] = launch_session->client_name;
    _env["SUNSHINE_CLIENT_WIDTH"] = std::to_string(launch_session->width);
    _env["SUNSHINE_CLIENT_HEIGHT"] = std::to_string(launch_session->height);
    _env["SUNSHINE_CLIENT_FPS"] = std::to_string(launch_session->fps);
    _env["SUNSHINE_CLIENT_HDR"] = launch_session->enable_hdr ? "true" : "false";
    _env["SUNSHINE_CLIENT_GCMAP"] = std::to_string(launch_session->gcmap);
    _env["SUNSHINE_CLIENT_HOST_AUDIO"] = launch_session->host_audio ? "true" : "false";
    _env["SUNSHINE_CLIENT_ENABLE_SOPS"] = launch_session->enable_sops ? "true" : "false";
    _env["SUNSHINE_CLIENT_ENABLE_MIC"] = launch_session->enable_mic ? "true" : "false";
    _env["SUNSHINE_CLIENT_CUSTOM_SCREEN_MODE"] = std::to_string(launch_session->custom_screen_mode);
    int channelCount = launch_session->surround_info & (65535);
    switch (channelCount) {
      case 2:
        _env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "2.0";
        break;
      case 6:
        _env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "5.1";
        break;
      case 8:
        _env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "7.1";
        break;
      case 12:
        _env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "7.1.4";
        break;
    }
    _env["SUNSHINE_CLIENT_AUDIO_SURROUND_PARAMS"] = launch_session->surround_params;
    // Whether the client is a touch device is decided during the launch request (nvhttp.cpp) and
    // sits on the launch session; the application only sees what is copied here. Without this line Sparxie's
    // automatic Endfield input never learned the device and every client got the PC interface.
    if (auto touch = launch_session->env.find("SUNSHINE_CLIENT_TOUCH"); touch != launch_session->env.end()) {
      if (auto value = touch->to_string(); !value.empty()) {
        _env["SUNSHINE_CLIENT_TOUCH"] = std::move(value);
      }
    }
    // Only launches with a splash get a fresh status-file context and send splash updates.
    // Clear the previous launch's context even for direct activations and Desktop.
    const bool splash_launcher_reports = launch_splash::command_reports_stages(_app.cmd);
    _env.erase("SUNSHINE_LAUNCH_ID");
    _env.erase("SUNSHINE_LAUNCH_STATUS_FILE");
    const auto splash = launch_splash::begin(_app, launch_splash::kind_e::launch);
    if (splash) {
      _env["SUNSHINE_LAUNCH_ID"] = splash->id;
      _env["SUNSHINE_LAUNCH_STATUS_FILE"] = splash->status_file.string();
    }
    if (!_app.output.empty() && _app.output != "null"sv) {
#ifdef _WIN32
      // fopen() interprets the filename as an ANSI string on Windows, so we must convert it
      // to UTF-16 and use the wchar_t variants for proper Unicode log file path support.
      auto woutput = platf::from_utf8(_app.output);
      // Use _SH_DENYNO to allow us to open this log file again for writing even if it is
      // still open from a previous execution. This is required to handle the case of a
      // detached process executing again while the previous process is still running.
      _pipe.reset(_wfsopen(woutput.c_str(), L"a", _SH_DENYNO));
#else
      _pipe.reset(fopen(_app.output.c_str(), "a"));
#endif
    }
    std::error_code ec;
    // Executed when returning from function
    auto fg = util::fail_guard([&]() {
      terminate();
    });
    for (; _app_prep_it != std::end(_app.prep_cmds); ++_app_prep_it) {
      auto &cmd = *_app_prep_it;

      // Skip empty commands
      if (cmd.do_cmd.empty()) {
        continue;
      }

      boost::filesystem::path working_dir = _app.working_dir.empty() ?
                                              find_working_directory(cmd.do_cmd, _env) :
                                              boost_path_from_utf8(_app.working_dir);
      BOOST_LOG(info) << "Executing Do Cmd: ["sv << cmd.do_cmd << ']';
      auto child = platf::run_command(cmd.elevated, true, cmd.do_cmd, working_dir, _env, _pipe.get(), ec, nullptr);

      if (ec) {
        // We don't want any prep commands failing launch of the desktop.
        // This is to prevent the issue where users reboot their PC and need to log in with Sunshine.
        // permission_denied is typically returned when the user impersonation fails, which can happen when user is not signed in yet.
        if (!(_app.cmd.empty() && ec == std::errc::permission_denied)) {
          BOOST_LOG(error) << "Couldn't run ["sv << cmd.do_cmd << "]: System: "sv << ec.message();
          if (splash) launch_splash::fail("prep");
          return -1;
        }

        BOOST_LOG(warning) << "Skipping Desktop prep command ["sv << cmd.do_cmd
                           << "] because Sunshine could not run it under the user's session: "sv << ec.message()
                           << ". Desktop streaming will continue, but this prep command's effect will not be applied."sv;
        ec.clear();
        continue;
      }

      child.wait(ec);
      if (ec) {
        BOOST_LOG(error) << '[' << cmd.do_cmd << "] wait failed with error code ["sv << ec << ']';
        return -1;
      }
      auto ret = child.exit_code();
      if (ret != 0) {
        BOOST_LOG(error) << '[' << cmd.do_cmd << "] exited with code ["sv << ret << ']';
        if (splash) launch_splash::fail("prep");
        return -1;
      }
    }

    for (auto &cmd : _app.detached) {
      boost::filesystem::path working_dir = _app.working_dir.empty() ?
                                              find_working_directory(cmd, _env) :
                                              boost_path_from_utf8(_app.working_dir);
      BOOST_LOG(info) << "Spawning ["sv << cmd << "] in ["sv << boost_path_to_utf8(working_dir) << ']';
      auto child = platf::run_command(_app.elevated, true, cmd, working_dir, _env, _pipe.get(), ec, nullptr);
      if (ec) {
        BOOST_LOG(warning) << "Couldn't spawn ["sv << cmd << "]: System: "sv << ec.message();
      }
      else {
        child.detach();
      }
    }

    if (_app.cmd.empty()) {
      BOOST_LOG(info) << "Executing [Desktop]"sv;
      placebo = true;
    }
    else {
      boost::filesystem::path working_dir = _app.working_dir.empty() ?
                                              find_working_directory(_app.cmd, _env) :
                                              boost_path_from_utf8(_app.working_dir);
      BOOST_LOG(info) << "Executing: ["sv << _app.cmd << "] in ["sv << boost_path_to_utf8(working_dir) << ']';
      // the splash is on the streamed display before the game starts (the game was seen first in a 2026-11-12 test); never longer than launch_splash::shown_wait_ms
      if (splash) launch_splash::wait_shown();
      // the game's settings and display for this stream; a game that starts directly may get size arguments for it
      const std::string stream_arguments = sparxie::before_launch(_app.name, _app.cmd, { launch_session->width, launch_session->height, launch_session->fps });
      _process = platf::run_command(_app.elevated, true, _app.cmd + stream_arguments, working_dir, _env, _pipe.get(), ec, &_process_group);
      if (ec) {
        BOOST_LOG(warning) << "Couldn't run ["sv << _app.cmd << "]: System: "sv << ec.message();
        if (splash) launch_splash::fail("start");
        return -1;
      }
      if (splash) launch_splash::note_started(static_cast<std::uint32_t>(_process.id()), splash_launcher_reports);
    }

    _app_launch_time = std::chrono::steady_clock::now();
    _launch_origin = origin;
    launch_session->app_instance = instance_id();

    fg.disable();

    return 0;
  }

  int
  proc_t::live_app_id() {
    if (placebo) {
      return _app_id;
    }
    else if (_app.wait_all && _process_group && platf::process_group_running((std::uintptr_t) _process_group.native_handle())) {
      // The app is still running if any process in the group is still running
      return _app_id;
    }
    else if (_process.running()) {
      // The app is still running only if the initial process launched is still running
      return _app_id;
    }
    else if (_app.auto_detach && _process.native_exit_code() == 0 &&
             std::chrono::steady_clock::now() - _app_launch_time < 5s) {
      BOOST_LOG(info) << "App exited gracefully within 5 seconds of launch. Treating the app as a detached command."sv;
      BOOST_LOG(info) << "Adjust this behavior in the Applications tab or apps.json if this is not what you want."sv;
      placebo = true;
      return _app_id;
    }
    return 0;
  }

  std::string
  proc_t::instance_id() const {
    return std::to_string(_app_launch_time.time_since_epoch().count());
  }

  std::optional<std::pair<int, std::string>>
  proc_t::resume_target(bool require_instance) {
    std::unique_lock lifecycle(_lifecycle_mutex, std::try_to_lock);
    if (require_instance && !lifecycle) return std::nullopt;
    // Legacy clients may resume during Panel cleanup, without an instance token.
    const auto id = running();
    return std::pair { id, lifecycle && id > 0 ? instance_id() : std::string {} };
  }

  proc_t::resume_guard_t
  proc_t::lock_resume_instance(const rtsp_stream::launch_session_t &ticket) {
    if (!ticket.require_same_instance) return {};
    // Avoid blocking the RTSP loop on a launch or an application's undo commands.
    std::unique_lock<std::recursive_mutex> lifecycle(_lifecycle_mutex, std::try_to_lock);
    if (!lifecycle) return { {}, resume_guard_t::status_e::busy };
    if (!ticket.matches_instance(live_app_id(), instance_id())) return { {}, resume_guard_t::status_e::stale };
    return { std::move(lifecycle) };
  }

  std::unique_lock<std::recursive_mutex>
  proc_t::lock_stopped_instance(const std::string &instance) {
    std::unique_lock<std::recursive_mutex> lifecycle(_lifecycle_mutex);
    if (instance != instance_id() || live_app_id() > 0) return {};
    return lifecycle;
  }

  int
  proc_t::running() {
#ifndef _WIN32
    // On POSIX OSes, we must periodically wait for our children to avoid
    // them becoming zombies. This must be synchronized carefully with
    // calls to bp::wait() and platf::process_group_running() which both
    // invoke waitpid() under the hood.
    auto reaper = util::fail_guard([]() {
      while (waitpid(-1, nullptr, WNOHANG) > 0);
    });
#endif

    if (const auto id = live_app_id(); id != 0) return id;

    // Perform cleanup actions now if needed
    if (_process) {
      BOOST_LOG(info) << "App exited with code ["sv << _process.native_exit_code() << ']';
      terminate();
    }

    return 0;
  }

  bool
  proc_t::placebo_running() const {
    return placebo;
  }

  bool
  proc_t::terminate_stream_app() {
    // A Panel launch can replace the old app while RTSP is joining sessions.
    // Check the owner and terminate under the same lifecycle lock.
    if (rtsp_stream::session_starting()) return false;
    std::lock_guard lifecycle(_lifecycle_mutex);
    if (!can_terminate_from_tray(_launch_origin, rtsp_stream::session_starting())) return false;
    terminate();
    return true;
  }

  void
  proc_t::terminate() {
    std::lock_guard lifecycle(_lifecycle_mutex);
    std::error_code ec;
    placebo = false;
    launch_splash::end();
    const bool had_process = static_cast<bool>(_process);
    terminate_process_group(_process, _process_group, _app.exit_timeout);
    // the application ended (the game quit or the stream did): the game settings its launch wrote go back
    if (had_process && !_app.cmd.empty()) sparxie::after_session(_app.name, _app.cmd);
    _process = boost::process::v1::child();
    _process_group = boost::process::v1::group();

    for (; _app_prep_it != _app_prep_begin; --_app_prep_it) {
      auto &cmd = *(_app_prep_it - 1);

      if (cmd.undo_cmd.empty()) {
        continue;
      }

      boost::filesystem::path working_dir = _app.working_dir.empty() ?
                                              find_working_directory(cmd.undo_cmd, _env) :
                                              boost_path_from_utf8(_app.working_dir);
      BOOST_LOG(info) << "Executing Undo Cmd: ["sv << cmd.undo_cmd << ']';
      auto child = platf::run_command(cmd.elevated, true, cmd.undo_cmd, working_dir, _env, _pipe.get(), ec, nullptr);

      if (ec) {
        BOOST_LOG(warning) << "System: "sv << ec.message();
      }

      child.wait();
      auto ret = child.exit_code();

      if (ret != 0) {
        BOOST_LOG(warning) << "Return code ["sv << ret << ']';
      }
    }

    _pipe.reset();
    bool has_run = _app_id > 0;
    if (has_run) {
      client_interface::record_session_end(_app.id, _app_launch_time);
    }
    // Only show the Stopped notification if we actually have an app to stop
    // Since terminate() is always run when a new app has started
    if (proc::proc.get_last_run_app_name().length() > 0 && has_run && !stream::session::has_active_video_sessions()) {
      tray_state::set_idle(proc::proc.get_last_run_app_name());
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
      system_tray::update_tray_stopped(proc::proc.get_last_run_app_name());
#endif

      // Same applies when restoring display state
      // display_device::session_t::get().restore_state();
    }

    if (has_run) {
      try {
        webhook::send_event_async(webhook::event_t {
          .type = webhook::event_type_t::NV_APP_TERMINATE,
          .timestamp = webhook::get_current_timestamp(),
          .app_name = _app.name,
          .app_id = _app_id });
      }
      catch (...) {
        BOOST_LOG(error) << "Webhook app termination event construction failed"sv;
      }
    }

    _app_id = -1;
    _launch_origin = launch_origin_e::standalone;

    // Reset mouse mode to auto when app terminates
    platf::set_mouse_mode(0);
    // Return to the global gamepad setting for the next application.
    platf::set_gamepad_mode(0);
  }

  const std::vector<ctx_t> &
  proc_t::get_apps() const {
    return _apps;
  }
  std::vector<ctx_t> &
  proc_t::get_apps() {
    return _apps;
  }
  namespace {
    // the list is replaced by a save on a request thread while others read it: the readers that take a snapshot and the replacement meet here
    std::shared_mutex &
    apps_guard() {
      static std::shared_mutex guard;
      return guard;
    }
  }  // namespace

  std::vector<ctx_t>
  apps_snapshot() {
    std::shared_lock lock { apps_guard() };
    return proc.get_apps();
  }

  void
  proc_t::set_apps(std::vector<ctx_t> apps) {
    std::unique_lock lock { apps_guard() };
    // Calculate uniqueEtag for the app list before moving apps
    std::string combined_info;
    for (const auto &app : apps) {
      combined_info += app.id + app.name;
    }

    // Use CRC32 for the tag, same as used elsewhere
    auto crc = calculate_crc32(combined_info);
    _apps_etag = std::to_string(crc);

    _apps = std::move(apps);
  }

  namespace {
    // The art part of the list tag is read from the files (a few stats per application), at most once in two seconds: the tag is a function of the files, so it stays the same until
    // a picture is written, and a client that asks often is not made to stat every application each time.
    struct art_tag_cache_t {
      std::mutex mutex;
      const void *owner = nullptr;
      std::string list_etag;
      std::string cover_style;  // the style the generated covers follow: a change of it is a new tag at once, not after the two seconds
      std::chrono::steady_clock::time_point at;
      std::string tag;
    };

    art_tag_cache_t &
    art_tag_cache() {
      static art_tag_cache_t cache;
      return cache;
    }
  }  // namespace

  std::string
  proc_t::get_apps_etag() const {
    // the play history is part of the list (FsLastPlayed, FsPlaySeconds): the file's time is part of the tag
    const auto list_etag = client_interface::combine_list_etag(_apps_etag, client_interface::play_facts_tag());
    // so is the art (FsArtVersion, and the hero/logo/icon/poster files behind it): a client that does not reopen the page asks for the list only when this tag changes
    auto &cache = art_tag_cache();
    std::lock_guard lock { cache.mutex };
    const auto now = std::chrono::steady_clock::now();
    const auto cover_style = config::generated_cover_style();
    if (cache.owner != this || cache.list_etag != _apps_etag || cache.cover_style != cover_style || cache.at.time_since_epoch().count() == 0 || now - cache.at >= std::chrono::seconds(2)) {
      std::string apps_art;
      for (const auto &app : _apps) {
        apps_art += app.id + ':' + app_art_version(app, true) + ';';
      }
      cache.owner = this;
      cache.list_etag = _apps_etag;
      cache.cover_style = cover_style;
      cache.at = now;
      cache.tag = std::move(apps_art);
    }
    return client_interface::combine_art_etag(list_etag, cache.tag);
  }

  const boost::process::v1::environment &
  proc_t::get_env() const {
    return _env;
  }
  boost::process::v1::environment &
  proc_t::get_env() {
    return _env;
  }
  void
  proc_t::set_env(boost::process::v1::environment env) {
    _env = std::move(env);
  }

  // Gets application image from application list.
  // Returns image from assets directory if found there.
  // Returns default image if image configuration is not set.
  // Returns http content-type header compatible image type.
  std::string
  proc_t::get_app_image(int app_id) {
    auto iter = std::find_if(_apps.begin(), _apps.end(), [&app_id](const auto app) {
      return app.id == std::to_string(app_id);
    });
    auto app_image_path = iter == _apps.end() ? std::string() : iter->image_path;

    return validate_app_image_path(app_image_path);
  }

  std::string
  proc_t::get_app_name(int app_id) {
    auto iter = std::find_if(_apps.begin(), _apps.end(), [&app_id](const auto app) {
      return app.id == std::to_string(app_id);
    });
    return iter == _apps.end() ? std::string() : iter->name;
  }

  std::string
  proc_t::get_app_cmd(int app_id) {
    auto iter = std::find_if(_apps.begin(), _apps.end(), [&app_id](const auto app) {
      return app.id == std::to_string(app_id);
    });
    return iter == _apps.end() ? std::string() : iter->cmd;
  }

  std::optional<unsigned long>
  proc_t::get_running_pid() const {
    if (!_process.valid()) {
      return std::nullopt;
    }
    return _process.id();
  }

  std::string
  proc_t::get_last_run_app_name() {
    return _app.name;
  }

  std::optional<rtsp_stream::synthetic_hdr_config_t>
  proc_t::get_app_rtx_hdr_config(int app_id) const {
    if (_app_id == app_id && _app_id > 0) {
      return _app.rtx_hdr;
    }
    std::shared_lock lock { apps_guard() };
    const auto app_id_string = std::to_string(app_id);
    const auto iter = std::find_if(_apps.begin(), _apps.end(), [&app_id_string](const auto &app) {
      return app.id == app_id_string;
    });
    return iter == _apps.end() ? std::nullopt : iter->rtx_hdr;
  }

  std::optional<rtsp_stream::dlssnr_config_t>
  proc_t::get_app_dlssnr_config(int app_id) const {
    if (_app_id == app_id && _app_id > 0) {
      return _app.dlssnr;
    }
    std::shared_lock lock { apps_guard() };
    const auto app_id_string = std::to_string(app_id);
    const auto iter = std::find_if(_apps.begin(), _apps.end(), [&app_id_string](const auto &app) {
      return app.id == app_id_string;
    });
    return iter == _apps.end() ? std::nullopt : iter->dlssnr;
  }

  void
  proc_t::run_menu_cmd(std::string cmd_id) {
    auto iter = std::find_if(_app.menu_cmds.begin(), _app.menu_cmds.end(), [&cmd_id](const auto menu_cmd) {
      return menu_cmd.id == cmd_id;
    });

    if (iter != _app.menu_cmds.end()) {
      auto cmd = iter->do_cmd;
      std::error_code ec;

      boost::filesystem::path working_dir = _app.working_dir.empty() ?
                                              find_working_directory(cmd, _env) :
                                              boost_path_from_utf8(_app.working_dir);
      auto child = platf::run_command(iter->elevated, true, cmd, working_dir, _env, nullptr, ec, nullptr);
      if (ec) {
        BOOST_LOG(warning) << "Couldn't run cmd ["sv << cmd << "]: System: "sv << ec.message();
      }
      else {
        BOOST_LOG(info) << "Executing cmd ["sv << cmd << "]"sv;
        child.detach();
      }
    }
    else {
      BOOST_LOG(warning) << "Couldn't find cmd ["sv << cmd_id << "]"sv;
      for (auto &cmd : _app.menu_cmds) {
        BOOST_LOG(warning) << "Menu cmd: ["sv << cmd.id << "]"sv;
      }
    }
  }

  proc_t::~proc_t() {
    // It's not safe to call terminate() here because our proc_t is a static variable
    // that may be destroyed after the Boost loggers have been destroyed. Instead,
    // we return a deinit_t to main() to handle termination when we're exiting.
    // Once we reach this point here, termination must have already happened.
    assert(!placebo);
    assert(!_process.running());
  }

  std::string_view::iterator
  find_match(std::string_view::iterator begin, std::string_view::iterator end) {
    int stack = 0;

    --begin;
    do {
      ++begin;
      switch (*begin) {
        case '(':
          ++stack;
          break;
        case ')':
          --stack;
      }
    } while (begin != end && stack != 0);

    if (begin == end) {
      throw std::out_of_range("Missing closing bracket \')\'");
    }
    return begin;
  }

  std::string
  parse_env_val(boost::process::v1::native_environment &env, const std::string_view &val_raw) {
    auto pos = std::begin(val_raw);
    auto dollar = std::find(pos, std::end(val_raw), '$');

    std::stringstream ss;

    while (dollar != std::end(val_raw)) {
      auto next = dollar + 1;
      if (next != std::end(val_raw)) {
        switch (*next) {
          case '(': {
            ss.write(pos, (dollar - pos));
            auto var_begin = next + 1;
            auto var_end = find_match(next, std::end(val_raw));
            auto var_name = std::string { var_begin, var_end };

#ifdef _WIN32
            // Windows treats environment variable names in a case-insensitive manner,
            // so we look for a case-insensitive match here. This is critical for
            // correctly appending to PATH on Windows.
            auto itr = std::find_if(env.cbegin(), env.cend(),
              [&](const auto &e) { return boost::iequals(e.get_name(), var_name); });
            if (itr != env.cend()) {
              // Use an existing case-insensitive match
              var_name = itr->get_name();
            }
#endif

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
      }
      else {
        dollar = next;
      }
    }

    ss.write(pos, (dollar - pos));

    return ss.str();
  }

  std::string
  app_art_asset_path(const ctx_t &app, std::string_view type) {
    if (type == "poster") return validate_app_image_path(app.image_path);
    std::string configured;
    if (type == "hero") configured = app.fs_facts.hero_path;
    if (type == "logo") configured = app.fs_facts.logo_path;
    if (type == "icon") configured = app.fs_facts.icon_path;
    if (configured.empty()) return {};
    // only an image is served: the configured path is the host administrator's, the client asks by name
    if (!client_interface::is_art_extension(file_handler::path_from_utf8(configured).extension().string())) return {};
    const std::array paths {
      file_handler::path_from_utf8(SUNSHINE_ASSETS_DIR) / file_handler::path_from_utf8(configured),
      platf::appdata() / "covers" / file_handler::path_from_utf8(configured),
      file_handler::path_from_utf8(configured),
    };
    for (const auto &path : paths) {
      if (std::filesystem::exists(path)) return file_handler::path_to_utf8(path);
    }
    return {};
  }

  namespace {
    // The local file a URL poster is saved as (covers/url_<hash><ext>); empty when the address does not end in an image extension.
    std::filesystem::path
    url_cover_file(const std::string &url) {
      auto stripped = url;
      if (const auto query_start = stripped.find('?'); query_start != std::string::npos) stripped = stripped.substr(0, query_start);
      const auto hash = std::hash<std::string> {}(url);
      const auto ext = std::filesystem::path(stripped).extension().string();
      std::string ext_lower = ext;
      std::transform(ext_lower.begin(), ext_lower.end(), ext_lower.begin(), ::tolower);
      if (ext_lower != ".png" && ext_lower != ".jpg" && ext_lower != ".jpeg" && ext_lower != ".bmp" && ext_lower != ".webp" && ext_lower != ".ico") return {};
      return platf::appdata() / "covers" / ("url_" + std::to_string(hash) + (ext.empty() ? ".png" : ext));
    }

    // The poster file of a plain path as validate_app_image_path would find it (assets, covers, as given), without logging and without downloading or the desktop picture; empty when none exists.
    std::string
    existing_poster_quietly(const std::string &image_path) {
      if (image_path.empty()) return DEFAULT_APP_IMAGE_PATH;
      if (image_path == "desktop") return {};
      // the same rules as validate_app_image_path: a file that is not a png or jpeg is the placeholder, and the old name of the Steam picture finds the one of the assets
      auto image_extension = file_handler::path_from_utf8(image_path).extension().string();
      boost::to_lower(image_extension);
      if (image_extension != ".png" && image_extension != ".jpg" && image_extension != ".jpeg") return DEFAULT_APP_IMAGE_PATH;
      const auto relative = file_handler::path_from_utf8(image_path);
      const std::array candidates {
        file_handler::path_from_utf8(SUNSHINE_ASSETS_DIR) / relative,
        platf::appdata() / "covers" / relative,
        image_path == "./assets/steam.png" ? file_handler::path_from_utf8(SUNSHINE_ASSETS_DIR "/steam.png") : std::filesystem::path {},
        relative,
      };
      std::error_code error;
      for (const auto &path : candidates)
        if (!path.empty() && std::filesystem::exists(path, error)) return file_handler::path_to_utf8(path);
      return {};
    }
  }  // namespace

  std::string
  default_app_image_path() {
    return DEFAULT_APP_IMAGE_PATH;
  }

  generated_cover::app_t
  cover_app(const ctx_t &app, bool quiet) {
    std::string poster;
    bool pending = false;
    if (!quiet) {
      poster = app_art_asset_path(app, "poster");
    }
    else if (app.image_path.rfind("http://", 0) == 0 || app.image_path.rfind("https://", 0) == 0) {
      // a downloaded picture is looked up, never fetched, by the application list tag
      const auto file = url_cover_file(app.image_path);
      std::error_code error;
      if (!file.empty() && std::filesystem::exists(file, error)) poster = file_handler::path_to_utf8(file);
      else if (!file.empty()) pending = true;  // a picture of its own that is not here yet: it is fetched when a client asks for it, not by the list
      else poster = DEFAULT_APP_IMAGE_PATH;
    }
    else {
      poster = existing_poster_quietly(app.image_path);
    }
    return generated_cover::app_t {
      .id = app.id,
      .name = app.name,
      .image_path = app.image_path,
      .poster_path = std::move(poster),
      .hero_path = app_art_asset_path(app, "hero"),
      .command = app.cmd,
      .working_dir = app.working_dir,
      .detached = app.detached,
      .cover_style = app.cover_style,
      .placeholder_path = DEFAULT_APP_IMAGE_PATH,
      .xbox_app = app.xbox_app,
      .poster_pending = pending,
    };
  }

  /// The version tag of the art of an application as it is now: the configured paths' own tag plus the size and the time of every present art file, so a file replaced under
  /// the same name is a new version (a client that was told `immutable` for a version asks again). A URL poster is not statted here: resolving it can download a picture.
  /// An application with no picture of its own shows a generated cover: its key is part of the version, so the switch from the placeholder to the cover (and a change of the
  /// style or of the cover design) makes a new version and the clients that keep art by version fetch the cover.
  std::string
  app_art_version(const ctx_t &app, bool quiet, std::string_view cover_style) {
    std::string files;
    const auto append = [&files](const char *type, const std::string &path) {
      if (path.empty()) return;
      files += client_interface::art_file_fact(type, file_handler::path_from_utf8(path));
    };
    if (app.image_path.rfind("http://", 0) != 0 && app.image_path.rfind("https://", 0) != 0) {
      // the list tag asks every couple of seconds: it takes the poster as the file system has it, and does not log a missing or unsupported poster each time
      append("poster", quiet ? existing_poster_quietly(app.image_path) : validate_app_image_path(app.image_path));
    }
    for (const auto *type : { "hero", "logo", "icon" }) append(type, app_art_asset_path(app, type));
    // the cover is looked up in the quiet way in both tags: the version never downloads a picture or logs. The Desktop entry streams the wallpaper, which changes with the person, not with the host: it adds nothing.
    if (app.image_path != "desktop") files += generated_cover::art_fact(cover_app(app, true), cover_style.empty() ? std::string_view { config::generated_cover_style() } : cover_style);
    return client_interface::live_art_version(app.fs_facts.art_version, files);
  }

  std::string
  validate_app_image_path(std::string app_image_path) {
    if (app_image_path.empty()) {
      return DEFAULT_APP_IMAGE_PATH;
    }

    // 处理网络图片下载
    if (app_image_path.find("http://") == 0 || app_image_path.find("https://") == 0) {
      try {
        std::string original_url = app_image_path;

        // 保存到本地 covers 目录 (User requested to save to covers instead of assets)
        const auto local_path = url_cover_file(original_url);
        if (local_path.empty()) {
          // 安全检查：验证文件扩展名
          BOOST_LOG(warning) << "Blocked download of non-image extension: " << std::filesystem::path(app_image_path.substr(0, app_image_path.find('?'))).extension().string();
          return DEFAULT_APP_IMAGE_PATH;
        }

        // 如果文件不存在则下载
        if (!std::filesystem::exists(local_path)) {
          // a cover that just failed is not asked for again (and not logged again) on every refresh of the list
          if (http::cover_download_recently_failed(original_url)) {
            return DEFAULT_APP_IMAGE_PATH;
          }
          BOOST_LOG(info) << "Downloading image from URL: " << original_url;
          if (!http::download_public_cover_image(original_url, file_handler::path_to_utf8(local_path))) {
            BOOST_LOG(warning) << "Failed to download image (or rejected by magic check) from URL: " << original_url;
            return DEFAULT_APP_IMAGE_PATH;
          }
        }

        app_image_path = file_handler::path_to_utf8(local_path);
      }
      catch (const std::exception &e) {
        BOOST_LOG(warning) << "Error processing image URL: " << e.what();
        return DEFAULT_APP_IMAGE_PATH;
      }
    }

    // 特殊处理：桌面壁纸
    if (app_image_path == "desktop") {
#ifdef _WIN32
      wchar_t wallpaperPathW[MAX_PATH] {};
      if (!SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, wallpaperPathW, 0) || !wallpaperPathW[0] || std::wstring_view(wallpaperPathW) == L"(None)") return {};
      auto wallpaperPath = platf::to_utf8(std::wstring(wallpaperPathW));
      BOOST_LOG(info) << "Use desktop image ["sv << wallpaperPath << ']';
      return wallpaperPath;
#else
      BOOST_LOG(warning) << "Desktop wallpaper path not supported on this platform";
      return DEFAULT_APP_IMAGE_PATH;
#endif
    }

    // 检查图像扩展名是否支持
    auto image_extension = file_handler::path_from_utf8(app_image_path).extension().string();
    boost::to_lower(image_extension);
    if (image_extension != ".png" && image_extension != ".jpg" && image_extension != ".jpeg") {
      BOOST_LOG(warning) << "Unsupported image extension: " << image_extension;
      return DEFAULT_APP_IMAGE_PATH;
    }

    // 检查各种可能的图像路径
    std::vector<std::string> paths_to_check = {
      // 1. 检查assets目录中的相对路径
      file_handler::path_to_utf8(file_handler::path_from_utf8(SUNSHINE_ASSETS_DIR) / file_handler::path_from_utf8(app_image_path)),
      // 2. 检查covers目录中的相对路径
      file_handler::path_to_utf8(platf::appdata() / "covers" / file_handler::path_from_utf8(app_image_path)),
      // 2. 处理旧的steam默认图像定义
      app_image_path == "./assets/steam.png" ? SUNSHINE_ASSETS_DIR "/steam.png" : "",
      // 3. 检查绝对路径
      app_image_path
    };

    for (const auto &path : paths_to_check) {
      if (!path.empty() && std::filesystem::exists(file_handler::path_from_utf8(path))) {
        return path;
      }
    }

    // 如果所有路径都不存在，返回默认图像
    BOOST_LOG(warning) << "Couldn't find app image at path ["sv << app_image_path << ']';
    return DEFAULT_APP_IMAGE_PATH;
  }

  std::optional<std::string>
  calculate_sha256(const std::string &filename) {
    crypto::md_ctx_t ctx { EVP_MD_CTX_create() };
    if (!ctx) {
      return std::nullopt;
    }

    if (!EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr)) {
      return std::nullopt;
    }

    // Read file and update calculated SHA
    char buf[1024 * 16];
    std::ifstream file(file_handler::path_from_utf8(filename), std::ifstream::binary);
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

  uint32_t
  calculate_crc32(const std::string &input) {
    boost::crc_32_type result;
    result.process_bytes(input.data(), input.length());
    return result.checksum();
  }

  std::tuple<std::string, std::string>
  calculate_app_id(const std::string &app_name, std::string app_image_path, int index) {
    // Generate id by hashing name with image data if present
    std::vector<std::string> to_hash;
    to_hash.push_back(app_name);

    // Fix for unstable AppID when wallpaper changes:
    // If the image path is "desktop", use the literal string "desktop" for hashing
    // instead of the resolved wallpaper path/content. This ensures the AppID
    // remains constant even if the user changes their wallpaper.
    if (app_image_path == "desktop") {
      to_hash.push_back("desktop");
    }
    else {
      auto file_path = validate_app_image_path(app_image_path);
      if (file_path != DEFAULT_APP_IMAGE_PATH) {
        auto file_hash = calculate_sha256(file_path);
        if (file_hash) {
          to_hash.push_back(file_hash.value());
        }
        else {
          // Fallback to just hashing image path
          to_hash.push_back(file_path);
        }
      }
    }

    // Create combined strings for hash
    std::stringstream ss;
    for_each(to_hash.begin(), to_hash.end(), [&ss](const std::string &s) { ss << s; });
    auto input_no_index = ss.str();
    ss << index;
    auto input_with_index = ss.str();

    // CRC32 then truncate to signed 32-bit range due to client limitations
    auto id_no_index = std::to_string(abs((int32_t) calculate_crc32(input_no_index)));
    auto id_with_index = std::to_string(abs((int32_t) calculate_crc32(input_with_index)));

    return std::make_tuple(id_no_index, id_with_index);
  }

  std::optional<proc::proc_t>
  parse(const std::string &file_name) {
    pt::ptree tree;
    int app_index = -1;
    int menu_index = -1;

    try {
      file_handler::read_json(file_name, tree);

      auto &apps_node = tree.get_child("apps"s);
      auto this_env = boost::this_process::environment();

      if (auto env_vars = tree.get_child_optional("env"s)) {
        for (auto &[name, val] : *env_vars) {
          this_env[name] = parse_env_val(this_env, val.get_value<std::string>());
        }
      }

      std::set<std::string> ids;
      std::vector<proc::ctx_t> apps;
      for (auto &[_, app_node] : apps_node) {
        ++app_index;
        proc::ctx_t ctx;

        auto prep_nodes_opt = app_node.get_child_optional("prep-cmd"s);
        auto menu_nodes_opt = app_node.get_child_optional("menu-cmd"s);
        auto detached_nodes_opt = app_node.get_child_optional("detached"s);
        auto exclude_global_prep = app_node.get_optional<bool>("exclude-global-prep-cmd"s);
        auto output = app_node.get_optional<std::string>("output"s);
        auto name = parse_env_val(this_env, app_node.get<std::string>("name"s));
        auto cmd = app_node.get_optional<std::string>("cmd"s);
        auto image_path = app_node.get_optional<std::string>("image-path"s);
        auto cover_style = app_node.get_optional<std::string>("cover-style"s);
        auto working_dir = app_node.get_optional<std::string>("working-dir"s);
        auto elevated = app_node.get_optional<bool>("elevated"s);
        auto auto_detach = app_node.get_optional<bool>("auto-detach"s);
        auto wait_all = app_node.get_optional<bool>("wait-all"s);
        auto exit_timeout = app_node.get_optional<int>("exit-timeout"s);
        auto mouse_mode = app_node.get_optional<int>("mouse-mode"s);
        auto gamepad = app_node.get_optional<std::string>("gamepad"s);
        auto rtx_hdr_node = app_node.get_child_optional("rtx-hdr"s);

        std::vector<proc::cmd_t> prep_cmds;
        if (!exclude_global_prep.value_or(false)) {
          prep_cmds.reserve(config::sunshine.prep_cmds.size());
          for (auto &prep_cmd : config::sunshine.prep_cmds) {
            auto do_cmd = parse_env_val(this_env, prep_cmd.do_cmd);
            auto undo_cmd = parse_env_val(this_env, prep_cmd.undo_cmd);

            prep_cmds.emplace_back(
              std::move(do_cmd),
              std::move(undo_cmd),
              std::move(prep_cmd.elevated));
          }
        }

        if (prep_nodes_opt) {
          auto &prep_nodes = *prep_nodes_opt;

          prep_cmds.reserve(prep_cmds.size() + prep_nodes.size());
          for (auto &[_, prep_node] : prep_nodes) {
            auto do_cmd = prep_node.get_optional<std::string>("do"s);
            auto undo_cmd = prep_node.get_optional<std::string>("undo"s);
            auto elevated = prep_node.get_optional<bool>("elevated");

            prep_cmds.emplace_back(
              parse_env_val(this_env, do_cmd.value_or("")),
              parse_env_val(this_env, undo_cmd.value_or("")),
              std::move(elevated.value_or(false)));
          }
        }

        std::vector<proc::scmd_t> menu_cmds;
        if (menu_nodes_opt) {
          auto &menu_nodes = *menu_nodes_opt;

          menu_cmds.reserve(menu_nodes.size());
          for (auto &[_, menu_node] : menu_nodes) {
            ++menu_index;
            auto id = menu_node.get<std::string>("id"s);
            auto name = menu_node.get<std::string>("name"s);
            auto do_cmd = parse_env_val(this_env, menu_node.get<std::string>("cmd"s));
            auto elevated = menu_node.get_optional<bool>("elevated");
            menu_cmds.emplace_back(std::move(id), std::move(name), std::move(do_cmd), std::move(elevated.value_or(false)));
          }
          menu_index = -1;
        }

        std::vector<std::string> detached;
        if (detached_nodes_opt) {
          auto &detached_nodes = *detached_nodes_opt;

          detached.reserve(detached_nodes.size());
          for (auto &[_, detached_val] : detached_nodes) {
            detached.emplace_back(parse_env_val(this_env, detached_val.get_value<std::string>()));
          }
        }

        if (output) {
          ctx.output = parse_env_val(this_env, *output);
        }

        if (cmd) {
          ctx.cmd = parse_env_val(this_env, *cmd);
        }

        if (working_dir) {
          ctx.working_dir = parse_env_val(this_env, *working_dir);
#ifdef _WIN32
          // The working directory, unlike the command itself, should not be quoted
          // when it contains spaces. Unlike POSIX, Windows forbids quotes in paths,
          // so we can safely strip them all out here to avoid confusing the user.
          boost::erase_all(ctx.working_dir, "\"");
#endif
        }

        if (image_path) {
          ctx.image_path = parse_env_val(this_env, *image_path);
        }
        ctx.cover_style = cover_style.value_or("auto");
        if (ctx.cover_style != "auto" && ctx.cover_style != "tonal" && ctx.cover_style != "monogram" &&
            ctx.cover_style != "icon" && ctx.cover_style != "editorial" && ctx.cover_style != "glass" &&
            ctx.cover_style != "geometric") {
          BOOST_LOG(warning) << "Ignoring invalid cover-style ["sv << ctx.cover_style << "] for app ["sv << name << ']';
          ctx.cover_style = "auto";
        }

        // a game application of the Sparxie component: the HoYoverse games and Sparxie itself ask for administrator rights in their manifest,
        // so started without them CreateProcess fails with ERROR_ELEVATION_REQUIRED (740) whatever the entry says
        ctx.elevated = elevated.value_or(false) || static_cast<bool>(app_node.get_child_optional("sparxie"s));
        ctx.auto_detach = auto_detach.value_or(true);
        ctx.wait_all = wait_all.value_or(true);
        ctx.mouse_mode = mouse_mode.value_or(0);
        if (!gamepad || gamepad->empty()) {
          ctx.gamepad_mode = 0;
        }
        else if (*gamepad == "auto"sv) {
          ctx.gamepad_mode = 1;
        }
        else if (*gamepad == "x360"sv) {
          ctx.gamepad_mode = 2;
        }
        else if (*gamepad == "ds4"sv) {
          ctx.gamepad_mode = 3;
        }
        else if (*gamepad == "ds5"sv) {
          ctx.gamepad_mode = 4;
        }
        else {
          BOOST_LOG(warning) << "Ignoring invalid per-app gamepad setting ["sv << *gamepad << "] for app ["sv << name << ']';
          ctx.gamepad_mode = 0;
        }
        ctx.exit_timeout = std::chrono::seconds { exit_timeout.value_or(5) };
        if (rtx_hdr_node) {
          const auto mode = rtx_hdr_node->get<std::string>("mode", "inherit");
          if (mode != "on" && mode != "off" && mode != "inherit") {
            BOOST_LOG(warning) << "Ignoring invalid RTX HDR mode ["sv << mode << "] for app ["sv << name << ']';
          }
          ctx.rtx_hdr = rtsp_stream::synthetic_hdr_config_t {
            .enabled = mode == "on",
            .contrast = std::clamp(rtx_hdr_node->get<int>("contrast", 0), -100, 100),
            .saturation = std::clamp(rtx_hdr_node->get<int>("saturation", 0), -100, 100),
            .middle_gray = std::clamp(rtx_hdr_node->get<int>("middle-gray", 50), 10, 100),
            .peak_nits = std::clamp(rtx_hdr_node->get<int>("peak-nits", 1000), 400, 1000),
          };
        }
        auto dlssnr_node = app_node.get_child_optional("dlssnr"s);
        if (dlssnr_node) {
          const auto mode = dlssnr_node->get<std::string>("mode", "inherit");
          if (mode != "on" && mode != "off" && mode != "inherit") {
            BOOST_LOG(warning) << "Ignoring invalid DLSS NR mode ["sv << mode << "] for app ["sv << name << ']';
          }
          if (mode == "on" || mode == "off") ctx.dlssnr = rtsp_stream::dlssnr_config_t {
            .enabled = mode == "on",
            .style = std::clamp(dlssnr_node->get<int>("style", 0), 0, 4),
            .motion_quality = std::clamp(dlssnr_node->get<int>("motion-quality", 0), 0, 3),
            .intensity = std::clamp(dlssnr_node->get<float>("intensity", 1.0f), 0.0f, 1.0f),
            .local_tone_strength = std::clamp(dlssnr_node->get<float>("local-tone-strength", 1.0f), 0.0f, 1.0f),
            .local_structure_strength = std::clamp(dlssnr_node->get<float>("local-structure-strength", 1.0f), 0.0f, 1.0f),
            .skin_structure_strength = std::clamp(dlssnr_node->get<float>("skin-structure-strength", 0.0f), 0.0f, 1.0f),
            .auto_mask = dlssnr_node->get<bool>("auto-mask", false),
            .ui_correction = dlssnr_node->get<bool>("ui-correction", false),
          };
        }

        ctx.default_id = app_node.get<std::string>(std::string { default_apps::default_id_key }, "");
        auto possible_ids = calculate_app_id(default_apps::id_name(app_node, name), ctx.image_path, app_index);
        if (ids.count(std::get<0>(possible_ids)) == 0) {
          // Avoid using index to generate id if possible
          ctx.id = std::get<0>(possible_ids);
        }
        else {
          // Fallback to include index on collision
          ctx.id = std::get<1>(possible_ids);
        }
        ids.insert(ctx.id);

        ctx.name = std::move(name);
        ctx.prep_cmds = std::move(prep_cmds);
        ctx.menu_cmds = std::move(menu_cmds);
        ctx.detached = std::move(detached);

        bool opens_big_screen = false;
#ifdef _WIN32
        opens_big_screen = default_apps::opens_big_screen(app_node);
#endif
        ctx.xbox_app = default_apps::signature_of(app_node) == default_apps::xbox_id;
        ctx.fs_facts = client_interface::make_app_facts(ctx.id, ctx.cmd, opens_big_screen, ctx.image_path, app_node);

        apps.emplace_back(std::move(ctx));
      }

      return proc::proc_t {
        std::move(this_env), std::move(apps)
      };
    }
    catch (std::exception &e) {
      std::ostringstream context;
      if (app_index >= 0) {
        context << " at apps[" << app_index << ']';
      }
      if (menu_index >= 0) {
        context << ".menu-cmd[" << menu_index << ']';
      }
      BOOST_LOG(error) << "Could not load application list [" << file_name << "]" << context.str() << ": " << e.what();
    }

    return std::nullopt;
  }

  void
  refresh(const std::string &file_name) {
    auto proc_opt = proc::parse(file_name);

    if (proc_opt) {
      // 如果当前有应用正在运行，需要保留动态环境变量（SUNSHINE_*）
      // 这些变量是在 execute() 中动态添加的，不应该被配置文件中的环境变量覆盖
      //
      // 环境变量构成说明：
      // 1. 系统环境变量：从 boost::this_process::environment() 获取（PATH、HOME 等）
      // 2. 配置文件环境变量：从 apps.json 的 env 节点读取（用户自定义）
      // 3. SUNSHINE_* 动态变量：在 execute() 时设置（串流会话相关）
      //
      // refresh() 时的行为：
      // - 系统环境变量和配置文件环境变量会被重新读取（反映最新状态）
      // - SUNSHINE_* 变量会被保留（确保正在运行的进程正常工作）
      if (proc.running()) {
        // 保存当前环境变量中的 SUNSHINE_* 动态变量
        const boost::process::v1::environment &current_env = proc.get_env();
        boost::process::v1::environment new_env = proc_opt->get_env();

        // 将当前环境变量中的 SUNSHINE_* 变量复制到新环境变量中
        for (const auto &entry : current_env) {
          const std::string &var_name = entry.get_name();
          if (var_name.find("SUNSHINE_") == 0) {
            new_env[var_name] = entry.to_string();
          }
        }

        proc.set_env(std::move(new_env));
      }
      else {
        // 没有应用运行时，可以安全地替换环境变量
        proc.set_env(proc_opt->get_env());
      }
      proc.set_apps(proc_opt->get_apps());
    }
  }
}  // namespace proc
