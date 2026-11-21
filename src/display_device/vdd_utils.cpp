// Shared includes for the platform-neutral mode-list helpers defined at the
// end of this file (outside the platform guards), plus headers both platform
// halves need. Platform-only includes stay inside their own half.
#include "vdd_utils.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include <boost/algorithm/string/trim.hpp>

#include "src/config.h"
#include "src/logging.h"
#include "src/vdd_client_identity.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN

#include "vdd_utils.h"

#include "vdd_ioctl.h"
#include "src/telemetry/telemetry.h"
#include "vdd_mode_list.h"

#include <algorithm>
#include <atomic>
#include <boost/algorithm/string.hpp>
#include <boost/filesystem.hpp>
#include <boost/process/v1.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>
#include <boost/uuid/name_generator_sha1.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_set>
#include <vector>

#include "src/globals.h"
#include "src/file_handler.h"
#include "src/platform/common.h"
#include "src/platform/run_command.h"
#include "src/platform/windows/display_device/windows_utils.h"
#include "src/rtsp.h"
#include "src/tray/system_tray.h"
#include "src/tray/system_tray_i18n.h"
#include "src/tray/tray_state.h"
#include "to_string.h"

namespace pt = boost::property_tree;

namespace display_device {
  namespace vdd_utils {

    const std::chrono::milliseconds kDefaultDebounceInterval { 2000 };

    // 上次切换显示器的时间点
    static std::chrono::steady_clock::time_point last_toggle_time { std::chrono::steady_clock::now() };
    // 防抖间隔
    static std::chrono::milliseconds debounce_interval { kDefaultDebounceInterval };
    // 上一次使用的客户端UUID，用于在没有提供UUID时使用
    static std::string last_used_client_uuid;

    namespace {
      std::atomic_bool hardware_cursor_live_enable_confirmed { false };

      bool
      orientation_swaps_axes(DWORD orientation) {
        return orientation == DMDO_90 || orientation == DMDO_270;
      }

      unsigned int
      orientation_degrees(DWORD orientation) {
        switch (orientation) {
          case DMDO_90:
            return 90;
          case DMDO_180:
            return 180;
          case DMDO_270:
            return 270;
          case DMDO_DEFAULT:
          default:
            return 0;
        }
      }

      std::vector<std::string>
      collect_physical_devices_for_preservation() {
        const auto topology = get_current_topology();
        const auto devices = enum_available_devices();
        std::vector<std::string> ordered_devices;
        std::unordered_set<std::string> included;

        const auto append = [&](const std::string &device_id) {
          const auto device_it = devices.find(device_id);
          const auto friendly_name = device_it != devices.end() ?
                                       device_it->second.friendly_name :
                                       get_display_friendly_name(device_id);
          if (friendly_name != ZAKO_NAME && included.insert(device_id).second) {
            ordered_devices.push_back(device_id);
          }
        };

        // Active topology order preserves the current primary display first.
        for (const auto &group : topology) {
          for (const auto &device_id : group) {
            append(device_id);
          }
        }

        if (ordered_devices.empty()) {
          // If no topology is active, preserve the enumerated primary first,
          // followed by the remaining physical displays.
          for (const auto &[device_id, device_info] : devices) {
            if (device_info.device_state == device_state_e::primary) {
              append(device_id);
            }
          }
          for (const auto &entry : devices) {
            append(entry.first);
          }
        }

        return ordered_devices;
      }
    }  // namespace

    vdd_status_t
    get_vdd_status() {
      vdd_status_t status;
      const auto adapter = vdd_ioctl::query_adapter_status();
      status.installed = adapter.present;
      status.problem_code_valid = adapter.problem_code_valid;
      status.problem_code = adapter.problem_code;
      status.running = status.installed && status.problem_code_valid && status.problem_code == 0;
      status.control_available = status.installed && vdd_ioctl::ping();
      status.monitor_active = !display_device::find_device_by_friendlyname(ZAKO_NAME).empty();

      status.state = classify_vdd_state(
        status.installed,
        status.running,
        status.control_available,
        status.problem_code_valid,
        status.problem_code);

      return status;
    }

    std::chrono::milliseconds
    calculate_exponential_backoff(int attempt) {
      auto delay = kInitialRetryDelay * (1 << attempt);
      return std::min(delay, kMaxRetryDelay);
    }

    bool
    execute_vdd_disable_enable_command() {
      static const std::string kDevManPath = file_handler::path_to_utf8(
        file_handler::path_from_utf8(SUNSHINE_ASSETS_DIR).parent_path() / "tools" / "DevManView.exe");
      static const std::string kDriverName = "Zako Display Adapter";
      static constexpr auto kAction = "disable_enable";

      boost::process::v1::environment _env = boost::this_process::environment();
      auto working_dir = boost::filesystem::path();
      std::error_code ec;

      std::string cmd = kDevManPath + " /" + kAction + " \"" + kDriverName + "\"";

      for (int attempt = 0; attempt < kMaxRetryCount; ++attempt) {
        auto child = platf::run_command(true, true, cmd, working_dir, _env, nullptr, ec, nullptr);
        if (!ec) {
          BOOST_LOG(info) << "成功执行VDD " << kAction << " 命令";
          child.detach();
          return true;
        }

        auto delay = calculate_exponential_backoff(attempt);
        BOOST_LOG(warning) << "执行VDD " << kAction << " 命令失败 (尝试 "
                           << (attempt + 1) << "/" << kMaxRetryCount
                           << "): " << ec.message() << ". 将在 "
                           << delay.count() << "ms 后重试";
        std::this_thread::sleep_for(delay);
      }

      BOOST_LOG(error) << "执行VDD " << kAction << " 命令失败，已达到最大重试次数";
      return false;
    }

    bool
    set_hardware_cursor_enabled(bool enabled) {
      const wchar_t *command = enabled ? L"HARDWARECURSOR true" : L"HARDWARECURSOR false";

      switch (vdd_ioctl::send_command(command)) {
        case vdd_ioctl::result::success:
          BOOST_LOG(info) << "VDD hardware cursor " << (enabled ? "enabled" : "disabled") << " (IOCTL)";
          return true;
        case vdd_ioctl::result::failed:
          BOOST_LOG(error) << "VDD hardware cursor command was rejected by driver";
          return false;
        case vdd_ioctl::result::interface_missing:
          BOOST_LOG(error) << "VDD hardware cursor command unavailable: IOCTL interface missing";
          return false;
      }
      return false;
    }

    bool
    persist_hardware_cursor_setting(bool enabled) {
      const auto settings_path = std::filesystem::path(platf::appdata()) / "vdd_settings.xml";

      try {
        pt::ptree root;
        if (std::filesystem::exists(settings_path)) {
          std::ifstream input(settings_path, std::ios::binary);
          if (!input.is_open()) {
            throw std::runtime_error("unable to open VDD settings for reading");
          }
          pt::read_xml(input, root);
        }

        root.put("vdd_settings.cursor.HardwareCursor", enabled ? "true" : "false");

        auto setting = boost::property_tree::xml_writer_make_settings<std::string>(' ', 2);
        std::ofstream output(settings_path, std::ios::binary | std::ios::trunc);
        if (!output.is_open()) {
          throw std::runtime_error("unable to open VDD settings for writing");
        }
        pt::write_xml(output, root, setting);
        output.flush();
        if (!output) {
          throw std::runtime_error("unable to write VDD settings");
        }
        return true;
      }
      catch (const std::exception &e) {
        BOOST_LOG(warning) << "Unable to persist VDD HardwareCursor setting: " << e.what();
        return false;
      }
    }

    bool
    hardware_cursor_export_enabled(std::string value) {
      boost::algorithm::trim(value);
      return boost::algorithm::iequals(value, "true") || value == "1";
    }

    bool
    ensure_hardware_cursor_enabled_for_capture(bool *changed) {
      if (changed) {
        *changed = false;
      }

      const auto settings_path = std::filesystem::path(platf::appdata()) / "vdd_settings.xml";
      bool persisted_enabled = false;

      try {
        if (std::filesystem::exists(settings_path)) {
          pt::ptree tree;
          std::ifstream input(settings_path, std::ios::binary);
          if (!input.is_open()) {
            throw std::runtime_error("unable to open VDD settings for reading");
          }
          pt::read_xml(input, tree);

          if (const auto value = tree.get_optional<std::string>("vdd_settings.cursor.HardwareCursor")) {
            persisted_enabled = hardware_cursor_export_enabled(*value);
          }
        }
      }
      catch (const std::exception &e) {
        BOOST_LOG(warning) << "Unable to inspect VDD HardwareCursor setting; will request cursor export for direct capture: " << e.what();
      }

      if (!hardware_cursor_export_needs_enable(
            persisted_enabled,
            hardware_cursor_live_enable_confirmed.load(std::memory_order_acquire))) {
        BOOST_LOG(debug) << "VDD hardware cursor export is enabled in settings and confirmed by the live driver";
        return true;
      }

      BOOST_LOG(info) << "Enabling VDD hardware cursor export for direct capture";
      bool persisted = persisted_enabled;
      if (!persisted) {
        for (int attempt = 0; attempt < kMaxRetryCount; ++attempt) {
          if (persist_hardware_cursor_setting(true)) {
            persisted = true;
            break;
          }

          std::this_thread::sleep_for(calculate_exponential_backoff(attempt));
        }
      }

      if (!persisted) {
        BOOST_LOG(error) << "Failed to persist VDD hardware cursor export before reloading the driver";
        return false;
      }

      // The VDD command reloads the driver synchronously and the driver reads
      // HardwareCursor from this file during reload. Persist first so it cannot
      // observe the old value and keep cursor export disabled in memory.
      if (!set_hardware_cursor_enabled(true)) {
        hardware_cursor_live_enable_confirmed.store(false, std::memory_order_release);
        BOOST_LOG(error) << "VDD hardware cursor export is persisted, but the live driver reload failed";
        return false;
      }

      hardware_cursor_live_enable_confirmed.store(true, std::memory_order_release);
      if (changed) {
        *changed = true;
      }
      return true;
    }

    // The mode-list parsing helpers (same_resolution, append_unique_*,
    // parse_vdd_resolution/parse_vdd_refresh_hz, rounded_*) are shared with the
    // Linux backend and defined at the end of this file.

    set_vdd_result
    set_vdd_session_mode(const parsed_config_t &config, const VddSettings &settings) {
      if (!config.resolution || !config.refresh_rate) {
        BOOST_LOG(debug) << "SETMODES skipped: session resolution or refresh rate is not set";
        return set_vdd_result::invalid_config;
      }

      auto session_refresh_hz = rounded_refresh_hz(*config.refresh_rate);
      if (!session_refresh_hz) {
        BOOST_LOG(warning) << "SETMODES skipped: invalid refresh rate " << to_string(*config.refresh_rate);
        return set_vdd_result::invalid_config;
      }

      // Bounded by the driver's mode and command-length limits; the requested
      // mode always fits, configured modes are left out by priority.
      const vdd_mode_list::vdd_mode_t requested { *config.resolution, *session_refresh_hz };
      const auto plan = vdd_mode_list::plan_modes(settings.resolution_modes, settings.refresh_rates_hz, *session_refresh_hz, &requested);
      const auto command_string = vdd_mode_list::format_setmodes_command(plan.modes);
      const auto mode_count = plan.modes.size();
      if (command_string.empty()) {
        BOOST_LOG(warning) << "SETMODES skipped: full VDD mode list is empty";
        return set_vdd_result::invalid_config;
      }
      if (plan.configured_left_out > 0) {
        BOOST_LOG(info) << "VDD mode list limited to " << mode_count << " modes; " << plan.configured_left_out
                        << " configured resolution and refresh-rate combination(s) left out (driver limit "
                        << vdd_mode_list::kMaxTotalModes << " modes)";
      }

      switch (vdd_ioctl::send_command(command_string)) {
        case vdd_ioctl::result::success:
          BOOST_LOG(info) << "VDD live mode list updated via SETMODES: " << mode_count
                          << " modes; requested " << to_string(*config.resolution)
                          << "@" << *session_refresh_hz << "Hz";
          return set_vdd_result::ok;
        case vdd_ioctl::result::failed:
          BOOST_LOG(warning) << "VDD SETMODES IOCTL failed";
          return set_vdd_result::failed;
        case vdd_ioctl::result::interface_missing:
          BOOST_LOG(debug) << "VDD SETMODES unavailable: IOCTL interface missing";
          return set_vdd_result::interface_missing;
      }

      return set_vdd_result::failed;
    }

    std::string
    generate_client_guid(const std::string &identifier) {
      // One canonical derivation, shared with the Linux side so both platforms
      // name a client's virtual display identically.
      return vdd_identity::guid_for_identifier(identifier);
    }

    /**
     * @brief 从客户端配置中获取物理尺寸
     * @param client_name 客户端名称
     * @return 物理尺寸结构，如果未找到则返回默认值（0,0）
     */
    physical_size_t
    get_client_physical_size(const std::string &client_name) {
      if (client_name.empty()) {
        return {};
      }

      try {
        pt::ptree clientArray;
        std::stringstream ss(config::get_clients_config());
        pt::read_json(ss, clientArray);

        for (const auto &client : clientArray) {
          if (client.second.get<std::string>("name", "") == client_name) {
            const std::string device_size = client.second.get<std::string>("deviceSize", "medium");
            // Size classes come from the canonical shared table.
            return client_physical_size_for_class(device_size);
          }
        }
      }
      catch (const std::exception &e) {
        BOOST_LOG(debug) << "获取客户端物理尺寸失败: " << e.what();
      }

      return {};
    }

    bool
    create_vdd_monitor(const std::string &client_identifier, const hdr_brightness_t &hdr_brightness, const physical_size_t &physical_size) {
      const auto status = get_vdd_status();
      if (!status.is_usable()) {
        const auto error_code = status.installed ? "VDD_DRIVER_UNAVAILABLE" : "VDD_DRIVER_NOT_INSTALLED";
        BOOST_LOG(error) << error_code << ": ZakoVDD must be installed and healthy before creating a virtual display. Open the Sunshine desktop VDD settings to install or repair it.";
        telemetry::driver_failed("vdd", "create", error_code);
        return false;
      }

      std::wstring command = L"CREATEMONITOR";

      // 如果没有提供UUID，使用上一次的UUID
      std::string identifier_to_use = client_identifier.empty() && !last_used_client_uuid.empty() ? last_used_client_uuid : client_identifier;

      if (identifier_to_use != client_identifier && !identifier_to_use.empty()) {
        BOOST_LOG(info) << "未提供客户端标识符，使用上一次的UUID: " << identifier_to_use;
      }

      // 生成GUID并构建命令
      std::string guid_str = generate_client_guid(identifier_to_use);
      if (!guid_str.empty()) {
        // 构建完整参数: {GUID}:[max_nits,min_nits,maxFALL][widthCm,heightCm]
        std::ostringstream param_stream;
        param_stream << guid_str << ":[" << hdr_brightness.max_nits << "," << hdr_brightness.min_nits << "," << hdr_brightness.max_full_nits << "]";

        // 如果提供了物理尺寸，添加到参数中
        if (physical_size.width_cm > 0.0f && physical_size.height_cm > 0.0f) {
          param_stream << "[" << physical_size.width_cm << "," << physical_size.height_cm << "]";
        }

        std::string param_str = param_stream.str();

        // 转换为宽字符并添加到命令
        int size_needed = MultiByteToWideChar(CP_UTF8, 0, param_str.c_str(), -1, NULL, 0);
        if (size_needed > 0) {
          std::vector<wchar_t> param_wide(size_needed);
          MultiByteToWideChar(CP_UTF8, 0, param_str.c_str(), -1, param_wide.data(), size_needed);
          command += L" " + std::wstring(param_wide.data());
        }

        std::ostringstream log_stream;
        log_stream << "创建虚拟显示器，客户端标识符: " << identifier_to_use
                   << ", GUID: " << guid_str
                   << ", HDR亮度范围: [" << hdr_brightness.max_nits << ", " << hdr_brightness.min_nits << ", " << hdr_brightness.max_full_nits << "]";
        if (physical_size.width_cm > 0.0f && physical_size.height_cm > 0.0f) {
          log_stream << ", 物理尺寸: [" << physical_size.width_cm << "cm, " << physical_size.height_cm << "cm]";
        }
        BOOST_LOG(info) << log_stream.str();
      }

      // 如果使用了有效的UUID，更新上一次使用的UUID
      if (!identifier_to_use.empty()) {
        last_used_client_uuid = identifier_to_use;
      }

      // 尝试通过 IOCTL 发送命令（带 GUID 或不带 GUID）
      switch (vdd_ioctl::send_command(command)) {
        case vdd_ioctl::result::success:
          tray_state::set_vdd_state(true, config::video.vdd_keep_enabled, config::video.vdd_headless_create_enabled, false);
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
          system_tray::update_vdd_menu();
#endif
          BOOST_LOG(info) << "创建虚拟显示器完成 (IOCTL)";
          return true;
        case vdd_ioctl::result::failed:
          BOOST_LOG(error) << "创建虚拟显示器失败 (IOCTL)";
          telemetry::driver_failed("vdd", "create", "VDD_IOCTL_FAILED");
          return false;
        case vdd_ioctl::result::interface_missing:
          BOOST_LOG(error) << "创建虚拟显示器失败: VDD IOCTL interface missing";
          telemetry::driver_failed("vdd", "create", "VDD_IOCTL_MISSING");
          return false;
      }
      return false;
    }

    bool
    destroy_vdd_monitor(std::string_view client_identifier) {
      // The Windows driver owns the virtual displays and tracks their clients
      // itself, so the identifier is only used by the Linux backend.
      (void) client_identifier;

      // 如果VDD已不存在，直接返回成功
      if (find_device_by_friendlyname(ZAKO_NAME).empty()) {
        BOOST_LOG(debug) << "VDD设备已不存在，跳过销毁";
        return true;
      }

      switch (vdd_ioctl::send_command(L"DESTROYMONITOR")) {
        case vdd_ioctl::result::success:
          BOOST_LOG(info) << "销毁虚拟显示器完成 (IOCTL)";
          break;
        case vdd_ioctl::result::failed:
          BOOST_LOG(error) << "销毁虚拟显示器失败 (IOCTL)";
          return false;
        case vdd_ioctl::result::interface_missing:
          BOOST_LOG(error) << "销毁虚拟显示器失败: VDD IOCTL interface missing";
          return false;
      }

      // 等待驱动程序完全卸载，避免WUDFHost.exe崩溃
      // 这是必要的，因为驱动程序卸载是异步的
      std::this_thread::sleep_for(std::chrono::milliseconds(500));

      tray_state::set_vdd_state(false, config::video.vdd_keep_enabled, config::video.vdd_headless_create_enabled, false);
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
      system_tray::update_vdd_menu();
#endif
      return true;
    }

    void
    destroy_vdd_monitor_nolog(std::string_view client_identifier) {
      (void) client_identifier;
      (void) vdd_ioctl::send_command(L"DESTROYMONITOR");
    }

    void
    disable_enable_vdd() {
      execute_vdd_disable_enable_command();
    }

    bool
    is_display_on() {
      return !find_device_by_friendlyname(ZAKO_NAME).empty();
    }

    bool
    create_vdd_monitor_noninteractive() {
      const auto physical_devices_before = collect_physical_devices_for_preservation();

      if (!create_vdd_monitor("", hdr_brightness_t {}, physical_size_t {})) {
        return false;
      }

      auto vdd_device_id = find_device_by_friendlyname(ZAKO_NAME);
      if (vdd_device_id.empty()) {
        std::this_thread::sleep_for(std::chrono::seconds(2));
        vdd_device_id = find_device_by_friendlyname(ZAKO_NAME);
      }
      if (vdd_device_id.empty()) {
        BOOST_LOG(warning) << "VDD was created but its display device was not found for topology setup";
        return true;
      }

      if (!ensure_vdd_extended_mode(vdd_device_id, physical_devices_before)) {
        BOOST_LOG(warning) << "VDD was created but extended topology setup did not complete";
      }
      return true;
    }

    bool
    toggle_display_power() {
      auto now = std::chrono::steady_clock::now();

      if (now - last_toggle_time < debounce_interval) {
        BOOST_LOG(debug) << "忽略快速重复的显示器开关请求，请等待"
                         << std::chrono::duration_cast<std::chrono::seconds>(
                              debounce_interval - (now - last_toggle_time))
                              .count()
                         << "秒";
        return false;
      }

      last_toggle_time = now;

      if (is_display_on()) {
        destroy_vdd_monitor({});
        return true;
      }

      // 创建前先确认
      std::wstring confirm_title = system_tray_i18n::utf8_to_wstring(system_tray_i18n::get_localized_string(system_tray_i18n::KEY_VDD_CONFIRM_CREATE_TITLE));
      std::wstring confirm_message = system_tray_i18n::utf8_to_wstring(system_tray_i18n::get_localized_string(system_tray_i18n::KEY_VDD_CONFIRM_CREATE_MSG));

      if (MessageBoxW(NULL, confirm_message.c_str(), confirm_title.c_str(), MB_OKCANCEL | MB_ICONQUESTION) == IDCANCEL) {
        BOOST_LOG(info) << system_tray_i18n::get_localized_string(system_tray_i18n::KEY_VDD_CANCEL_CREATE_LOG);
        return false;
      }

      if (!create_vdd_monitor("", vdd_utils::hdr_brightness_t {}, vdd_utils::physical_size_t {})) {
        return false;
      }

      // 保存创建虚拟显示器前的物理设备列表
      // 同时从所有可用设备中查找物理显示器（包括可能被禁用的）
      const auto physical_devices_before = collect_physical_devices_for_preservation();

      // 后台线程确保VDD处于扩展模式，并进行二次确认
      std::thread([vdd_device_id = find_device_by_friendlyname(ZAKO_NAME), physical_devices_before]() mutable {
        if (vdd_device_id.empty()) {
          std::this_thread::sleep_for(std::chrono::seconds(2));
          vdd_device_id = find_device_by_friendlyname(ZAKO_NAME);
        }

        if (vdd_device_id.empty()) {
          BOOST_LOG(warning) << "无法找到基地显示器设备，跳过配置";
        }
        else {
          BOOST_LOG(info) << "找到基地显示器设备: " << vdd_device_id;

          if (ensure_vdd_extended_mode(vdd_device_id, physical_devices_before)) {
            BOOST_LOG(info) << "已确保基地显示器处于扩展模式";
          }
        }

        // 创建后二次确认，20秒超时
        constexpr auto timeout = std::chrono::seconds(20);
        std::wstring dialog_title = system_tray_i18n::utf8_to_wstring(system_tray_i18n::get_localized_string(system_tray_i18n::KEY_VDD_CONFIRM_KEEP_TITLE));
        std::wstring confirm_message = system_tray_i18n::utf8_to_wstring(system_tray_i18n::get_localized_string(system_tray_i18n::KEY_VDD_CONFIRM_KEEP_MSG));

        auto future = std::async(std::launch::async, [&]() {
          return MessageBoxW(nullptr, confirm_message.c_str(), dialog_title.c_str(), MB_YESNO | MB_ICONQUESTION) == IDYES;
        });

        if (future.wait_for(timeout) == std::future_status::ready && future.get()) {
          BOOST_LOG(info) << "用户确认保留基地显示器";
          return;
        }

        BOOST_LOG(info) << "用户未确认或超时，自动销毁基地显示器";

        std::wstring w_dialog_title = system_tray_i18n::utf8_to_wstring(system_tray_i18n::get_localized_string(system_tray_i18n::KEY_VDD_CONFIRM_KEEP_TITLE));
        if (HWND hwnd = FindWindowW(L"#32770", w_dialog_title.c_str()); hwnd && IsWindow(hwnd)) {
          PostMessage(hwnd, WM_COMMAND, MAKEWPARAM(IDNO, BN_CLICKED), 0);
          PostMessage(hwnd, WM_CLOSE, 0, 0);

          for (int i = 0; i < 5 && IsWindow(hwnd); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
          }

          if (IsWindow(hwnd)) {
            BOOST_LOG(warning) << "无法正常关闭确认窗口，尝试终止窗口进程";
            EndDialog(hwnd, IDNO);
          }
        }

        destroy_vdd_monitor({});
      }).detach();

      return true;
    }

    // prepare_vdd_settings() is shared with the Linux backend and defined at
    // the end of this file.

    bool
    is_mode_advertised(const std::string &device_id, const display_mode_t &requested_mode) {
      if (device_id.empty() || requested_mode.refresh_rate.denominator == 0) {
        return false;
      }

      const auto devices = enum_available_devices();
      const auto device_it = devices.find(device_id);
      if (device_it == std::end(devices) || device_it->second.display_name.empty()) {
        return false;
      }

      const auto &display_name = device_it->second.display_name;
      const std::wstring wide_display_name(display_name.begin(), display_name.end());
      DEVMODEW current_mode {};
      current_mode.dmSize = sizeof(current_mode);
      const bool orientation_known =
        EnumDisplaySettingsW(wide_display_name.c_str(), ENUM_CURRENT_SETTINGS, &current_mode) &&
        (current_mode.dmFields & DM_DISPLAYORIENTATION) != 0;
      const bool swaps_axes = orientation_known && orientation_swaps_axes(current_mode.dmDisplayOrientation);

      for (DWORD index = 0; index < 4096; ++index) {
        DEVMODEW mode {};
        mode.dmSize = sizeof(mode);
        if (!EnumDisplaySettingsW(wide_display_name.c_str(), index, &mode)) {
          break;
        }

        const auto match = classify_advertised_mode(
          mode.dmPelsWidth,
          mode.dmPelsHeight,
          mode.dmDisplayFrequency,
          requested_mode,
          swaps_axes);
        if (match == advertised_mode_match_e::rotation_equivalent) {
          BOOST_LOG(info) << "VDD mode "
                          << requested_mode.resolution.width << 'x' << requested_mode.resolution.height
                          << " is available through the current "
                          << orientation_degrees(current_mode.dmDisplayOrientation)
                          << "-degree display orientation; reusing the existing monitor";
        }
        if (match != advertised_mode_match_e::none) {
          return true;
        }
      }

      return false;
    }

    bool
    wait_for_mode_publication(const std::string &device_id, const display_mode_t &requested_mode,
                              std::string_view /*client_identifier*/) {
      // Windows keeps a single virtual display per session, so the requesting client
      // cannot select between two candidates; the parameter only exists to keep one
      // signature in the shared header.
      const auto deadline = std::chrono::steady_clock::now() + kModePublicationTimeout;
      auto poll_delay = kModePublicationInitialPoll;

      while (true) {
        if (is_mode_advertised(device_id, requested_mode)) {
          return true;
        }

        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
          return false;
        }

        std::this_thread::sleep_for(std::min(
          poll_delay,
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)));
        poll_delay = std::min(kModePublicationMaxPoll, poll_delay * 2);
      }
    }

    bool
    ensure_vdd_extended_mode(const std::string &device_id, const std::vector<std::string> &physical_devices_to_preserve) {
      if (device_id.empty()) {
        return false;
      }

      auto current_topology = get_current_topology();

      // 查找VDD所在的拓扑组
      std::size_t vdd_group_index = SIZE_MAX;
      for (std::size_t i = 0; i < current_topology.size(); ++i) {
        if (std::find(current_topology[i].begin(), current_topology[i].end(), device_id) != current_topology[i].end()) {
          vdd_group_index = i;
          break;
        }
      }

      if (vdd_group_index == SIZE_MAX) {
        // A cold-created IDDCX monitor can be available to DisplayConfig while
        // remaining absent from the active topology (and therefore have no
        // \\.\DISPLAYn name). Add it as an independent extended display.
        active_topology_t new_topology = current_topology;
        std::unordered_set<std::string> included;
        for (const auto &group : new_topology) {
          included.insert(group.begin(), group.end());
        }

        for (const auto &physical_id : physical_devices_to_preserve) {
          if (physical_id != device_id && included.insert(physical_id).second) {
            new_topology.push_back({ physical_id });
          }
        }
        new_topology.push_back({ device_id });

        if (!is_topology_valid(new_topology) || !set_topology(new_topology)) {
          BOOST_LOG(error) << "Failed to add inactive VDD to the extended topology";
          return false;
        }

        BOOST_LOG(info) << "Added inactive VDD to the extended topology";
        return true;
      }

      // 检查是否需要切换
      bool is_duplicated = current_topology[vdd_group_index].size() > 1;
      bool is_vdd_only = (current_topology.size() == 1 && current_topology[0].size() == 1 && current_topology[0][0] == device_id);

      if (!is_duplicated && !is_vdd_only) {
        BOOST_LOG(debug) << "VDD已经是扩展模式";
        return true;
      }

      BOOST_LOG(info) << "检测到VDD处于" << (is_vdd_only ? "仅启用" : "复制") << "模式，切换到扩展模式";

      // 构建新拓扑：分离VDD，保留其他设备
      active_topology_t new_topology;
      std::unordered_set<std::string> included;

      for (std::size_t i = 0; i < current_topology.size(); ++i) {
        const auto &group = current_topology[i];

        if (i == vdd_group_index) {
          // 分离VDD到独立组
          for (const auto &id : group) {
            new_topology.push_back({ id });
            included.insert(id);
          }
        }
        else {
          for (const auto &id : group) {
            included.insert(id);
          }
          new_topology.push_back(group);
        }
      }

      // 添加缺失的物理显示器
      auto all_devices = enum_available_devices();
      for (const auto &physical_id : physical_devices_to_preserve) {
        if (included.count(physical_id) == 0 && all_devices.find(physical_id) != all_devices.end()) {
          new_topology.push_back({ physical_id });
          BOOST_LOG(info) << "添加物理显示器到拓扑: " << physical_id;
        }
      }

      if (!is_topology_valid(new_topology) || !set_topology(new_topology)) {
        BOOST_LOG(error) << "设置拓扑失败";
        return false;
      }

      BOOST_LOG(info) << "成功切换到扩展模式";
      return true;
    }

    bool
    set_hdr_state(bool enable_hdr) {
      auto vdd_device_id = find_device_by_friendlyname(ZAKO_NAME);
      if (vdd_device_id.empty()) {
        BOOST_LOG(info) << "未找到虚拟显示器设备，跳过HDR状态设置";
        return true;
      }

      std::unordered_set<std::string> vdd_device_ids = { vdd_device_id };
      auto current_hdr_states = get_current_hdr_states(vdd_device_ids);

      auto hdr_state_it = current_hdr_states.find(vdd_device_id);
      if (hdr_state_it == current_hdr_states.end()) {
        BOOST_LOG(info) << "虚拟显示器不支持HDR或状态未知";
        return true;
      }

      hdr_state_e target_state = enable_hdr ? hdr_state_e::enabled : hdr_state_e::disabled;
      if (hdr_state_it->second == target_state) {
        BOOST_LOG(info) << "虚拟显示器HDR状态已是目标状态";
        return true;
      }

      hdr_state_map_t new_hdr_states;
      new_hdr_states[vdd_device_id] = target_state;

      const std::string action = enable_hdr ? "启用" : "关闭";
      BOOST_LOG(info) << "正在" << action << "虚拟显示器HDR...";

      if (set_hdr_states(new_hdr_states)) {
        BOOST_LOG(info) << "成功" << action << "虚拟显示器HDR";
        return true;
      }

      BOOST_LOG(warning) << action << "虚拟显示器HDR失败";
      return false;
    }

    bool
    apply_vdd_prep(const std::string &vdd_device_id, parsed_config_t::vdd_prep_e vdd_prep,
      const boost::optional<device_info_map_t> &pre_vdd_devices) {
      if (vdd_device_id.empty()) {
        BOOST_LOG(info) << "VDD设备ID为空，跳过vdd_prep处理";
        return true;
      }

      if (vdd_prep == parsed_config_t::vdd_prep_e::no_operation) {
        BOOST_LOG(info) << "vdd_prep设置为无操作，跳过物理显示器处理";
        return true;
      }

      // 从 pre_vdd_devices（VDD创建前保存的设备列表）中获取物理显示器，
      // 确保即使 VDD 创建后物理屏变 inactive 也能正确识别
      std::vector<std::string> physical_devices;
      std::string original_primary_id;
      const auto is_active_physical_display = [](const device_info_t &info) {
        return info.friendly_name != ZAKO_NAME &&
               (info.device_state == device_state_e::active ||
                info.device_state == device_state_e::primary);
      };

      if (pre_vdd_devices) {
        // 使用 VDD 创建前保存的设备信息（可靠）
        for (const auto &[device_id, info] : *pre_vdd_devices) {
          if (is_active_physical_display(info)) {
            physical_devices.push_back(device_id);
            if (info.device_state == device_state_e::primary) {
              original_primary_id = device_id;
            }
          }
        }
        BOOST_LOG(info) << "使用pre-VDD设备列表: " << physical_devices.size() << "个物理显示器"
                        << (original_primary_id.empty() ? "" : ", 原主屏: " + original_primary_id);
      }
      else {
        // 回退：从当前设备枚举中获取（VDD创建前未保存时的兜底逻辑）
        BOOST_LOG(warning) << "未提供pre-VDD设备列表，从当前设备枚举中查找物理显示器";
        const auto all_devices = enum_available_devices();
        for (const auto &[device_id, info] : all_devices) {
          if (device_id != vdd_device_id && is_active_physical_display(info)) {
            physical_devices.push_back(device_id);
            if (info.device_state == device_state_e::primary) {
              original_primary_id = device_id;
            }
          }
        }
      }

      // 确保原主屏在列表最前面（set_topology 中第一组拥有主屏优先权）
      if (!original_primary_id.empty()) {
        auto it = std::find(physical_devices.begin(), physical_devices.end(), original_primary_id);
        if (it != physical_devices.begin() && it != physical_devices.end()) {
          std::rotate(physical_devices.begin(), it, it + 1);
        }
      }

      if (physical_devices.empty()) {
        // Continue building a VDD-only topology. This is required on headless
        // systems where a cold-created monitor is not activated automatically.
        BOOST_LOG(debug) << "No physical displays to preserve; activating a VDD-only topology";
      }

      active_topology_t new_topology;

      switch (vdd_prep) {
        case parsed_config_t::vdd_prep_e::vdd_as_primary: {
          // VDD为主屏模式：VDD放在第一位（主屏），物理显示器作为扩展显示器
          BOOST_LOG(info) << "应用vdd_prep: VDD为主屏，物理显示器为副屏";
          // VDD单独一组（放在第一位作为主显示器）
          new_topology.push_back({ vdd_device_id });
          // 每个物理显示器单独一组（扩展模式）
          for (const auto &physical_id : physical_devices) {
            new_topology.push_back({ physical_id });
          }
          break;
        }

        case parsed_config_t::vdd_prep_e::vdd_as_secondary: {
          // VDD为副屏模式：物理显示器为主屏，VDD作为扩展显示器
          BOOST_LOG(info) << "应用vdd_prep: 物理显示器为主屏，VDD为副屏";
          // 不能按物理显示器的枚举顺序选择主屏；枚举结果不保证首个设备就是原主屏。
          // 先放入 VDD 创建前识别的原主屏，避免把副屏误设为主屏。
          if (!original_primary_id.empty() && original_primary_id != vdd_device_id) {
            new_topology.push_back({ original_primary_id });
          }
          for (const auto &physical_id : physical_devices) {
            if (physical_id != original_primary_id) {
              new_topology.push_back({ physical_id });
            }
          }
          // VDD单独一组（作为副显示器）
          new_topology.push_back({ vdd_device_id });
          break;
        }

        case parsed_config_t::vdd_prep_e::display_off: {
          // 熄屏模式：只保留VDD，关闭所有物理显示器
          BOOST_LOG(info) << "应用vdd_prep: 关闭物理显示器";
          new_topology.push_back({ vdd_device_id });
          // 不添加物理显示器，它们将被禁用
          break;
        }

        default:
          return true;
      }

      if (!is_topology_valid(new_topology)) {
        BOOST_LOG(error) << "新拓扑无效";
        return false;
      }

      BOOST_LOG(info) << "vdd_prep 目标拓扑: " << to_string(new_topology);

      const bool topology_applied = set_topology(new_topology);
      if (!topology_applied) {
        BOOST_LOG(error) << "设置拓扑失败";
        return false;
      }

      BOOST_LOG(info) << "成功应用vdd_prep设置";
      BOOST_LOG(debug) << "vdd_prep 执行后显示设备: " << to_string(enum_available_devices());
      return true;
    }
  }  // namespace vdd_utils
}  // namespace display_device

#else  // !_WIN32

// Linux virtual display backend (native).
//
// ZakoVDD is a Windows driver; on Linux the same session semantics are
// implemented directly: generate an EDID for the requested mode and override
// a spare connector with it via debugfs, then force the connector on so the
// compositor gains an extra output that KMS capture can target. Physical
// displays are never touched. Writing debugfs/sysfs requires elevated file
// capabilities on the sunshine binary (see the packaging install hook).

#include "vdd_utils.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(SUNSHINE_BUILD_DRM)
// libcap and libdrm are only linked when the build found both of them
// (cmake/compile_definitions/linux.cmake: LIBDRM_FOUND AND LIBCAP_FOUND). The
// virtual display backend degrades to the compositor-driven path without them,
// so nothing here may reference them unconditionally.
#include <sys/capability.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <tuple>
#include <unordered_map>

#include "src/config.h"
#include "src/display_device/display_device.h"
#include "src/logging.h"
#include "src/platform/common.h"
#include "src/platform/linux/compositor_output.h"
#include "src/platform/linux/kscreen_backend.h"
#include "src/platform/linux/kscreen_modes.h"
#include "src/platform/linux/vdd_edid.h"
#include "src/platform/linux/vdd_instances.h"
#include "src/platform/linux/vdd_primary_plan.h"

namespace pt = boost::property_tree;

namespace display_device::vdd_utils {

  // The attribution rules are pure and live with the other platform modules;
  // the backend keeps only the state the rules are applied to.
  namespace vdd_instances = platf::vdd_instances;
  namespace vdd_primary = platf::vdd_primary;

  using namespace std::literals;

  namespace {
    namespace fs = std::filesystem;

    constexpr auto k_debugfs_dri = "/sys/kernel/debug/dri";

    std::mutex state_mutex;

#if defined(SUNSHINE_BUILD_DRM)
    /**
     * @brief RAII: lift the permitted file capabilities (granted by the
     *        packaging install hook) into the effective set for the duration
     *        of the scope, restoring the previous state on destruction.
     */
    class elevated_caps {
    public:
      elevated_caps() {
        caps = cap_get_proc();
        if (!caps) {
          return;
        }
        const cap_value_t values[] = { CAP_SYS_ADMIN, CAP_DAC_OVERRIDE, CAP_DAC_READ_SEARCH, CAP_SYS_PTRACE };
        if (cap_set_flag(caps, CAP_EFFECTIVE, 4, values, CAP_SET) || cap_set_proc(caps)) {
          BOOST_LOG(debug) << "vdd: failed to raise capabilities (unprivileged build?)"sv;
        }
      }

      ~elevated_caps() {
        if (!caps) {
          return;
        }
        const cap_value_t values[] = { CAP_SYS_ADMIN, CAP_DAC_OVERRIDE, CAP_DAC_READ_SEARCH, CAP_SYS_PTRACE };
        if (cap_set_flag(caps, CAP_EFFECTIVE, 4, values, CAP_CLEAR) || cap_set_proc(caps)) {
          BOOST_LOG(debug) << "vdd: failed to drop capabilities"sv;
        }
        cap_free(caps);
      }

      elevated_caps(const elevated_caps &) = delete;
      elevated_caps &
      operator=(const elevated_caps &) = delete;

      cap_t caps {};
    };
#else
    /**
     * @brief Stand-in for builds without libcap: the effective set cannot be
     *        raised, so the debugfs writes rely on the binary already carrying
     *        the capabilities in its effective set (setcap ...+ep).
     */
    class elevated_caps {
    public:
      elevated_caps() = default;
      // User-declared so the stand-in is not trivially destructible: every
      // scope that needs elevated capabilities declares one on purpose, and a
      // trivial type would only earn a -Wunused-variable for it here.
      ~elevated_caps() {}  // user-provided on purpose: see the comment above
      elevated_caps(const elevated_caps &) = delete;
      elevated_caps &
      operator=(const elevated_caps &) = delete;
    };
#endif  // SUNSHINE_BUILD_DRM

    // Virtual display session state, guarded by state_mutex.
    bool active { false };
    std::string active_card;        // e.g. "card1"
    std::string active_connector;   // e.g. "DP-1"
    std::string active_status_path; // e.g. /sys/class/drm/card1-DP-1/status
    std::string active_edid_path;   // e.g. /sys/kernel/debug/dri/0000:01:00.0/DP-1/edid_override
    std::string active_edid_content;  // Last written EDID, for mode-switch dedup
    // Connectors whose physical outputs were turned off for an exclusive
    // (display_off) session, by name ("eDP-1"): the name works for both the
    // sysfs status node and the compositor's output, and it survives a crash
    // through the state file below.
    std::vector<std::string> offlined_physical_outputs;
    parsed_config_t::vdd_prep_e last_prep { parsed_config_t::vdd_prep_e::no_operation };
    // The physical connector that held the primary role before the first
    // virtual display was prepared (upstream 0219abe2 records the same thing
    // for the Windows topology). Kept until the last virtual display is gone so
    // the role can be handed back to that screen instead of to whichever
    // connector the compositor happens to see last.
    std::string original_primary_connector;
    vdd_edid::edid_options active_edid_opts;  // Personalization captured at create
    unsigned int cached_width { 1920 };
    unsigned int cached_height { 1080 };
    unsigned int cached_refresh_hz { 60 };
    // Set once a client session has configured the cached mode; before that,
    // manual creation (tray/headless) applies config::video.vdd_manual_*.
    bool cached_from_session { false };
    // Mode lists the session prepared, including the resolution and refresh
    // rate the client asked for. Windows keeps the equivalent list in the
    // driver (SETMODES) and the created monitor advertises it; on Linux the
    // EDID built at creation must use the same cross product, so the settings
    // have to survive from set_vdd_session_mode() to create_vdd_monitor().
    std::optional<VddSettings> session_mode_settings;

    /**
     * @brief One virtual display: a connector carrying our EDID override, and
     *        the client it belongs to.
     * @details This is the Linux counterpart of the Windows driver's per-client
     *          monitor object. On Windows two clients stream onto two driver
     *          instances; here they must be two hijacked connectors, so the
     *          platform layer has to remember which connector belongs to whom
     *          instead of keeping one slot and rebuilding it per client.
     */
    struct instance_t {
      std::string client_identifier;  ///< "" when the display was created without one.
      std::uint32_t serial { 0 };     ///< EDID serial number: the client's identity on the wire.
      std::string card;               ///< e.g. "card1".
      std::string connector;          ///< e.g. "DP-1".
      std::string status_path;        ///< /sys/class/drm/card1-DP-1/status.
      std::string edid_path;          ///< debugfs edid_override node.
      std::string edid_content;       ///< Last written EDID, for mode-switch dedup.
      vdd_edid::edid_options edid_opts;
      unsigned int width { 1920 };
      unsigned int height { 1080 };
      unsigned int refresh_hz { 60 };
      bool from_session { false };
      std::optional<VddSettings> session_mode_settings;
    };

    /**
     * @brief Every virtual display this process owns.
     * @details The session fields above describe exactly one of them — the
     *          selected instance — which is what keeps every existing caller
     *          (encoding, mode publication, status) working unchanged:
     *          store_current_locked() and load_instance_locked() move the
     *          shared fields between the table and the view.
     */
    std::vector<instance_t> instances;
    std::size_t selected_instance { vdd_instances::npos };

    /**
     * @brief Session mode a client asked for before it had a display.
     * @details `set_vdd_session_mode()` runs before the virtual display is
     *          created, and with two clients the shared fields describe the
     *          *other* client's display at that moment. Keeping the request per
     *          client is what lets creation publish the right mode without
     *          touching a display it does not own.
     */
    struct pending_mode_t {
      unsigned int width { 0 };
      unsigned int height { 0 };
      unsigned int refresh_hz { 0 };
      VddSettings settings;
    };
    std::unordered_map<std::string, pending_mode_t> pending_session_modes;

    /// Defined further down; the instance table needs it before that point.
    bool
    connector_status_is(const std::string &status_path, const std::string &value);

    /**
     * @brief Capture the shared session fields into the selected instance.
     * @note Caller holds state_mutex.
     */
    void
    store_current_locked() {
      if (selected_instance == vdd_instances::npos || selected_instance >= instances.size()) {
        return;
      }

      auto &instance = instances[selected_instance];
      instance.client_identifier = active_edid_opts.client_identifier;
      instance.card = active_card;
      instance.connector = active_connector;
      instance.status_path = active_status_path;
      instance.edid_path = active_edid_path;
      instance.edid_content = active_edid_content;
      instance.edid_opts = active_edid_opts;
      instance.width = cached_width;
      instance.height = cached_height;
      instance.refresh_hz = cached_refresh_hz;
      instance.from_session = cached_from_session;
      instance.session_mode_settings = session_mode_settings;
    }

    /**
     * @brief Make an instance's own state the shared session state.
     * @note Caller holds state_mutex.
     */
    void
    load_instance_locked(std::size_t index) {
      if (index >= instances.size()) {
        return;
      }

      const auto &instance = instances[index];
      selected_instance = index;
      active = true;
      active_card = instance.card;
      active_connector = instance.connector;
      active_status_path = instance.status_path;
      active_edid_path = instance.edid_path;
      active_edid_content = instance.edid_content;
      active_edid_opts = instance.edid_opts;
      cached_width = instance.width;
      cached_height = instance.height;
      cached_refresh_hz = instance.refresh_hz;
      cached_from_session = instance.from_session;
      session_mode_settings = instance.session_mode_settings;
    }

    /**
     * @brief Forget the shared session state without touching any connector.
     * @note Caller holds state_mutex.
     */
    void
    clear_view_locked() {
      selected_instance = vdd_instances::npos;
      active = false;
      active_card.clear();
      active_connector.clear();
      active_status_path.clear();
      active_edid_path.clear();
      active_edid_content.clear();
      cached_from_session = false;
      session_mode_settings.reset();
    }

    /// The table as the pure attribution helpers see it.
    std::vector<vdd_instances::record_t>
    records_locked() {
      std::vector<vdd_instances::record_t> records;
      records.reserve(instances.size());
      for (const auto &instance : instances) {
        records.push_back(vdd_instances::record_t {
          .client_identifier = instance.client_identifier,
          .serial = instance.serial,
          .connector = instance.connector,
          .live = !instance.status_path.empty() && connector_status_is(instance.status_path, "connected"),
        });
      }
      return records;
    }

    /**
     * @brief The instance a request belongs to, or npos.
     * @note Caller holds state_mutex.
     */
    std::size_t
    find_instance_locked(std::string_view client_identifier) {
      return vdd_instances::find(records_locked(), client_identifier, selected_instance);
    }

    /**
     * @brief Drop a record and keep the selection consistent.
     * @note Caller holds state_mutex.
     */
    void
    erase_instance_locked(std::size_t index) {
      if (index >= instances.size()) {
        return;
      }
      instances.erase(instances.begin() + static_cast<std::ptrdiff_t>(index));
      if (selected_instance == index) {
        // Fall back to whatever else is still live, so a later request without
        // an identity is not left without a display to attach to.
        std::size_t fallback = vdd_instances::npos;
        for (std::size_t i = instances.size(); i-- > 0;) {
          if (connector_status_is(instances[i].status_path, "connected")) {
            fallback = i;
            break;
          }
        }
        if (fallback == vdd_instances::npos && !instances.empty()) {
          fallback = instances.size() - 1;
        }

        if (fallback != vdd_instances::npos) {
          load_instance_locked(fallback);
        }
        else {
          clear_view_locked();
        }
      }
      else if (selected_instance != vdd_instances::npos && selected_instance > index) {
        --selected_instance;
      }
    }

    bool
    write_text_file(const std::string &path, const std::string &content) {
      std::ofstream out { path, std::ios::binary | std::ios::trunc };
      if (!out) {
        return false;
      }
      out << content;
      out.flush();
      return static_cast<bool>(out);
    }

    /**
     * @brief Ask the compositor to re-read the DRM connector list.
     * @details Forcing a connector on writes its `status` attribute, which only
     *          emits a uevent for that connector device. KWin does not listen to
     *          those: kwin 6.8 `src/backends/drm/drm_backend.cpp:174` builds its
     *          monitor with `filterSubsystemDevType("drm", "drm_minor")`, and
     *          `handleUdevEvent()` (:190-191) drops every device whose sysname is
     *          not a `cardN` primary node. The result is a connector that reads
     *          `connected` in sysfs while KScreen never lists it, so every
     *          compositor-mediated step afterwards dies on "Output with name or
     *          uuid DP-2 not found". Writing `change` to the card's own uevent
     *          file is what makes KWin call `updateOutputs()` and pick the
     *          connector up; it is the same synthetic event
     *          `udevadm trigger --action=change` sends.
     */
    bool
    notify_compositor(const std::string &card) {
      const std::string path = "/sys/class/drm/" + card + "/uevent";
      if (!write_text_file(path, "change")) {
        BOOST_LOG(warning) << "vdd: cannot ask the compositor to re-read "sv << card << " ["sv << path << "]: "sv << strerror(errno);
        return false;
      }
      return true;
    }

    /**
     * @brief Record the connectors an exclusive session switched off.
     * @details A forced-off connector reads as plain "disconnected" in sysfs,
     *          so a process that did not do the switching cannot tell it from an
     *          unplugged one. Persisting the list is what lets a later process
     *          put the screen back after a crash.
     */
    std::string
    offlined_state_path() {
      return (std::filesystem::path { platf::appdata() } / "vdd_offlined_physicals.txt").string();
    }

    void
    persist_offlined_physicals() {
      std::ofstream out { offlined_state_path(), std::ios::trunc };
      if (!out) {
        BOOST_LOG(warning) << "vdd: cannot record the powered-off physical outputs in "sv << offlined_state_path();
        return;
      }
      for (const auto &connector : offlined_physical_outputs) {
        out << connector << '\n';
      }
    }

    void
    load_persisted_offlined_physicals() {
      std::ifstream in { offlined_state_path() };
      std::string line;
      while (std::getline(in, line)) {
        if (!line.empty() && std::find(offlined_physical_outputs.begin(), offlined_physical_outputs.end(), line) == offlined_physical_outputs.end()) {
          offlined_physical_outputs.emplace_back(std::move(line));
        }
      }
    }

    void
    clear_persisted_offlined_physicals() {
      std::error_code ec;
      std::filesystem::remove(offlined_state_path(), ec);
    }

    /**
     * @brief The sysfs status node of a connector name, if the card exposes it.
     */
    std::string
    status_path_for_connector(const std::string &connector) {
      std::error_code ec;
      for (const auto &entry : std::filesystem::directory_iterator { "/sys/class/drm", ec }) {
        const auto name = entry.path().filename().string();
        if (name.rfind("card", 0) != 0 || name.find('-') == std::string::npos) {
          continue;
        }
        if (name.substr(name.find('-') + 1) == connector) {
          return (entry.path() / "status").string();
        }
      }
      return {};
    }

    /**
     * @brief Put the physical outputs of an exclusive session back.
     * @details Runs on teardown and for anything a previous process left behind
     *          (loaded from the state file). Safe to call multiple times.
     */
    void
    restore_offlined_physicals() {
      if (offlined_physical_outputs.empty()) {
        load_persisted_offlined_physicals();
      }

      for (const auto &connector : offlined_physical_outputs) {
        // "detect", not "on": clear any leftover DRM force from an older build
        // and let the kernel re-detect, instead of forcing the connector
        // connected (which would fabricate a phantom output for a panel that
        // has since been unplugged).
        if (const auto status_path = status_path_for_connector(connector); !status_path.empty()) {
          write_text_file(status_path, "detect");
        }

        // A compositor-side disable is undone through the compositor, which
        // owns the layout.
        if (platf::kscreen::session_supports_kscreen()) {
          platf::kscreen::run("output." + connector + ".enable", std::chrono::milliseconds { 10'000 });
        }

        BOOST_LOG(info) << "vdd: restored physical output "sv << connector;
      }

      offlined_physical_outputs.clear();
      clear_persisted_offlined_physicals();
    }

    std::string
    connector_name_for_status(const std::string &status_path) {
      // status_path = /sys/class/drm/card1-DP-2/status
      const auto dir = status_path.substr(0, status_path.find_last_of('/'));    // /sys/class/drm/card1-DP-2
      const auto file = dir.substr(dir.find_last_of('/') + 1);                  // card1-DP-2
      return file.substr(file.find('-') + 1);                                   // DP-2
    }

#if defined(SUNSHINE_BUILD_DRM)
    // The helpers below talk to libdrm directly, so they only exist when the
    // build found it (cmake/compile_definitions/linux.cmake defines
    // SUNSHINE_BUILD_DRM for LIBDRM_FOUND AND LIBCAP_FOUND). Without it the
    // virtual display is still brought up, by the compositor alone.
    std::string_view
    kms_connector_prefix(std::uint32_t type) {
      switch (type) {
        case DRM_MODE_CONNECTOR_DisplayPort: return "DP"sv;
        case DRM_MODE_CONNECTOR_HDMIA: return "HDMI-A"sv;
        case DRM_MODE_CONNECTOR_HDMIB: return "HDMI-B"sv;
        case DRM_MODE_CONNECTOR_eDP: return "eDP"sv;
        case DRM_MODE_CONNECTOR_VGA: return "VGA"sv;
        default: return "Unknown"sv;
      }
    }

    drmModeConnectorPtr
    find_connector_by_name(int fd, drmModeResPtr res, const std::string &connector) {
      for (int i = 0; i < res->count_connectors; ++i) {
        drmModeConnectorPtr conn = drmModeGetConnector(fd, res->connectors[i]);
        if (!conn) {
          continue;
        }
        const std::string name = std::string { kms_connector_prefix(conn->connector_type) } + "-" + std::to_string(conn->connector_type_id);
        if (name == connector) {
          return conn;
        }
        drmModeFreeConnector(conn);
      }
      return nullptr;
    }

    std::uint32_t
    find_free_crtc(int fd, drmModeResPtr res, const std::string &connector) {
      // A CRTC is free when no connected connector's encoder is driving it.
      (void) connector;
      for (int i = 0; i < res->count_crtcs; ++i) {
        const std::uint32_t crtc_id = res->crtcs[i];
        bool in_use = false;
        for (int j = 0; j < res->count_connectors && !in_use; ++j) {
          drmModeConnectorPtr conn = drmModeGetConnector(fd, res->connectors[j]);
          if (!conn) {
            continue;
          }
          if (conn->encoder_id) {
            if (drmModeEncoderPtr enc = drmModeGetEncoder(fd, conn->encoder_id)) {
              in_use = enc->crtc_id == crtc_id;
              drmModeFreeEncoder(enc);
            }
          }
          drmModeFreeConnector(conn);
        }
        if (!in_use) {
          return crtc_id;
        }
      }
      return 0;
    }
#endif  // SUNSHINE_BUILD_DRM

#if defined(SUNSHINE_BUILD_DRM)
    bool
    find_master_holder(const std::string &dev_path, pid_t *out_pid, int *out_fd) {
      std::vector<std::pair<pid_t, int>> candidates;
      std::error_code ec;
      for (const auto &proc : fs::directory_iterator { "/proc", ec }) {
        const auto name = proc.path().filename().string();
        if (name.empty() || !std::all_of(name.begin(), name.end(), [](unsigned char ch) { return std::isdigit(ch); })) {
          continue;
        }
        const auto pid = static_cast<pid_t>(std::atoi(name.c_str()));
        if (pid == ::getpid()) {
          continue;
        }
        for (const auto &fd_entry : fs::directory_iterator { proc.path() / "fd", ec }) {
          std::error_code link_ec;
          const auto target = fs::read_symlink(fd_entry.path(), link_ec);
          if (link_ec || target.string() != dev_path) {
            continue;
          }
          candidates.emplace_back(pid, std::atoi(fd_entry.path().filename().c_str()));
        }
      }

      // The real DRM master is the candidate on which dropping master works.
      for (const auto &[pid, target_fd] : candidates) {
        const int pidfd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
        if (pidfd < 0) {
          continue;
        }
        const int dup_fd = static_cast<int>(::syscall(SYS_pidfd_getfd, pidfd, target_fd, 0));
        ::close(pidfd);
        if (dup_fd < 0) {
          continue;
        }
        if (drmIoctl(dup_fd, DRM_IOCTL_DROP_MASTER, nullptr) == 0) {
          drmIoctl(dup_fd, DRM_IOCTL_SET_MASTER, nullptr);  // restore while we keep looking
          // A duplicated descriptor shares the holder's file description, so
          // the restored master state survives dropping our reference.
          ::close(dup_fd);
          BOOST_LOG(debug) << "vdd: DRM master held by pid "sv << pid << " fd "sv << target_fd;
          *out_pid = pid;
          *out_fd = target_fd;
          return true;
        }
        ::close(dup_fd);
      }
      return false;
    }
#else
    bool
    find_master_holder(const std::string &dev_path, pid_t *out_pid, int *out_fd) {
      // Built without libdrm: there is no master to borrow, and the
      // compositor-driven path is the only one that can light the connector.
      (void) dev_path;
      (void) out_pid;
      (void) out_fd;
      return false;
    }
#endif  // SUNSHINE_BUILD_DRM

    /**
     * @brief Ask the compositor to light up a connector.
     * @details The DRM-level CRTC assignment is what actually brings the output
     *          up; this is the compositor-side nudge that makes it paint. Which
     *          command that is per desktop lives in
     *          platf::compositor_output::enable_command() (pure, unit-tested --
     *          a self-recursive dispatch here already cost one field crash).
     *          Unknown sessions are a no-op: compositors normally enable a
     *          newly connected output themselves, so this must never be treated
     *          as a failure.
     */
    void
    enable_output_via_compositor(const std::string &connector) {
      const char *xdg_desktop = ::getenv("XDG_CURRENT_DESKTOP");
      const std::string desktop = xdg_desktop ? xdg_desktop : "";
      const bool niri = platf::compositor_output::niri_session();

      // A session with NIRI_SOCKET is niri even when the desktop string claims
      // KDE for toolkit compatibility; kscreen-doctor does not exist there and
      // would block until the 10 s timeout.
      const auto command = platf::compositor_output::enable_command(
        niri ? std::string {} : desktop,
        connector,
        niri,
        platf::compositor_output::tool_available("wlr-randr"),
        ::getenv("DISPLAY") != nullptr,
        platf::compositor_output::tool_available("xrandr"));

      if (!command.empty()) {
        run_logged(command);
        return;
      }

      static std::atomic<bool> logged { false };
      if (!logged.exchange(true)) {
        BOOST_LOG(info) << "vdd: no compositor output control for ["sv << desktop
                        << "]; relying on the compositor to auto-enable new outputs"sv;
      }
    }

    /**
     * @brief Outcome of a single compositor query.
     * @details `absent` is evidence ("the compositor answered and did not list
     *          the connector"); `unavailable` is the absence of evidence (the
     *          query failed or timed out). Only the former may feed a decision:
     *          a probe that never answered says nothing about what the
     *          compositor sees, and a status forced connector takes seconds to
     *          surface while the query itself stalls behind the compositor's
     *          own re-enumeration.
     */
    enum class compositor_probe_e {
      seen,
      absent,
      unavailable,
    };

    /**
     * @brief Whether the compositor currently exposes the connector as an
     *        output. kscreen-doctor is the only observable; sessions without
     *        KScreen cannot be queried and callers fall back to the DRM-level
     *        signals.
     * @details The cooldown is bypassed here on purpose: when this runs, the
     *          caller has just written a connector event and is waiting for the
     *          compositor to react. A slow probe of our own must never arm the
     *          cooldown that hides the compositor's answer for the next 20 s.
     */
    compositor_probe_e
    probe_compositor_connector(const std::string &connector) {
      if (!platf::kscreen::session_supports_kscreen() || !platf::kscreen::probe_allowed(true)) {
        return compositor_probe_e::unavailable;
      }

      const auto result = platf::kscreen::run("-o", platf::kscreen::kProbeTimeout);
      if (result.exit_code != 0) {
        platf::kscreen::note_unavailable(result.exit_code < 0 ? "kscreen-doctor did not respond" : "kscreen-doctor failed");
        return compositor_probe_e::unavailable;
      }
      platf::kscreen::note_available();

      // Stripped lines look like "Output: 1 DP-2 <uuid>"; match the name field,
      // not a substring — a connector-name substring could turn up inside the
      // uuid of an unrelated output.
      std::istringstream stream { result.output };
      std::string line;
      while (std::getline(stream, line)) {
        if (line.rfind("Output:", 0) != 0) {
          continue;
        }
        std::istringstream fields { line };
        std::string tag, index, name;
        fields >> tag >> index >> name;
        if (name == connector) {
          return compositor_probe_e::seen;
        }
      }
      return compositor_probe_e::absent;
    }

    /**
     * @brief What a compositor wait learned.
     * @details `probed` distinguishes "the compositor never listed it" from
     *          "the compositor never answered"; a decision to give up needs the
     *          former, otherwise a single slow query turns into a failed
     *          stream.
     */
    struct compositor_wait_t {
      bool seen { false };
      bool probed { false };
    };

    /**
     * @brief Wait for the compositor to surface a freshly (re)connected
     *        connector as an output.
     * @details The status write emits a DRM uevent and current KWin reprobes,
     *          enables the output and assigns the CRTC itself, usually within
     *          a second. That activation is one-shot: racing it with the
     *          master-steal modeset in force_crtc_assignment() fails KWin's
     *          atomic commit and it drops the output for good, leaving every
     *          compositor-mediated step after this (mode set, topology, HDR)
     *          to die on an output kscreen never lists. Give the compositor
     *          the first chance; the CRTC steal is the fallback for
     *          compositors that ignore status-forced connectors.
     * @details The card event is re-sent while waiting: KWin coalesces changes
     *          that arrive while it is already re-enumerating, and a single
     *          event lost that way costs the whole connector.
     */
    compositor_wait_t
    wait_for_compositor_output(const std::string &connector, const std::string &card, std::chrono::milliseconds timeout) {
      if (!platf::kscreen::session_supports_kscreen()) {
        return {};
      }

      constexpr auto renotify_interval = std::chrono::milliseconds { 2500 };
      const auto deadline = std::chrono::steady_clock::now() + timeout;
      auto next_renotify = std::chrono::steady_clock::now() + renotify_interval;
      compositor_wait_t wait;

      while (true) {
        switch (probe_compositor_connector(connector)) {
          case compositor_probe_e::seen:
            return { true, true };
          case compositor_probe_e::absent:
            wait.probed = true;
            break;
          case compositor_probe_e::unavailable:
            break;
        }

        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
          return wait;
        }
        if (!card.empty() && now >= next_renotify) {
          notify_compositor(card);
          next_renotify = now + renotify_interval;
        }
        std::this_thread::sleep_for(kCompositorProbeInterval);
      }
    }

    /**
     * @brief Best-effort "make this output the primary display" hint, keyed
     *        by desktop environment. There is no DRM-level primary concept,
     *        so each desktop gets its native mechanism; unsupported desktops
     *        degrade to an extended-only layout (logged).
     */
    void
    hint_primary_output(const std::string &connector, int priority) {
      // KDE: kscreen priority, 1 = primary
      const char *xdg_desktop = ::getenv("XDG_CURRENT_DESKTOP");
      const std::string desktop = xdg_desktop ? xdg_desktop : "";

      auto kde_hint = [&]() {
        if (!platf::kscreen::session_supports_kscreen()) {
          // No KScreen here (niri/wlroots/X11, or started before the desktop):
          // the command would only hang for 10 s and then fail.
          return;
        }
        if (priority == 1) {
          run_logged("kscreen-doctor output." + connector + ".priority.1");
        } else {
          run_logged("kscreen-doctor output." + connector + ".priority.2");
        }
      };

      if (desktop.find("KDE") != std::string::npos || desktop.find("plasma") != std::string::npos) {
        kde_hint();
        return;
      }

      if (desktop.find("GNOME") != std::string::npos || desktop.find("ubuntu:GNOME") != std::string::npos) {
        // Mutter picks the primary from its DisplayConfig state; there is no
        // simple one-shot setter, so only note the limitation.
        BOOST_LOG(info) << "vdd: GNOME has no simple primary-output setter; "sv << connector
                        << " stays in the extended layout"sv;
        return;
      }

      if (platf::compositor_output::niri_session()) {
        // niri has no primary-output concept at all: every output is part of
        // one scrollable layout, so there is nothing to hint.
        BOOST_LOG(info) << "vdd: niri has no primary-output concept; "sv << connector
                        << " joins the layout"sv;
        return;
      }

      BOOST_LOG(info) << "vdd: desktop environment ["sv << desktop << "] has no primary-output hint; "
                      << connector << " remains part of the extended layout"sv;
      (void) kde_hint;
      (void) priority;
    }

#if defined(SUNSHINE_BUILD_DRM)
    /**
     * @brief Assign a CRTC to a connected connector: temporarily take DRM
     *        master from the compositor (pidfd borrow), create a dumb
     *        framebuffer in the connector's preferred mode and run the
     *        modeset. Compositor-agnostic. The dumb fb intentionally outlives
     *        the call - it backs the scanout of the virtual display.
     */
    bool
    force_crtc_assignment(const std::string &dev_path, const std::string &connector) {
      const int probe_fd = ::open(dev_path.c_str(), O_RDWR | O_CLOEXEC);
      if (probe_fd < 0) {
        return false;
      }

      std::uint32_t connector_id = 0;
      std::uint32_t crtc_id = 0;
      drmModeModeInfo mode {};
      {
        drmModeResPtr res = drmModeGetResources(probe_fd);
        if (res) {
          if (drmModeConnectorPtr conn = find_connector_by_name(probe_fd, res, connector)) {
            if (conn->connection == DRM_MODE_CONNECTED && conn->count_modes > 0) {
              if (conn->encoder_id) {
                drmModeFreeConnector(conn);
                drmModeFreeResources(res);
                ::close(probe_fd);
                return true;  // already lit
              }
              connector_id = conn->connector_id;
              mode = conn->modes[0];
              crtc_id = find_free_crtc(probe_fd, res, connector);
            }
            drmModeFreeConnector(conn);
          }
          drmModeFreeResources(res);
        }
        ::close(probe_fd);
      }

      if (!connector_id || !crtc_id) {
        return false;
      }

      pid_t holder_pid = -1;
      int holder_fd = -1;
      if (!find_master_holder(dev_path, &holder_pid, &holder_fd)) {
        BOOST_LOG(warning) << "vdd: no DRM master holder found on "sv << dev_path;
        return false;
      }

      const int pidfd = static_cast<int>(::syscall(SYS_pidfd_open, holder_pid, 0));
      if (pidfd < 0) {
        return false;
      }
      const int dup_fd = static_cast<int>(::syscall(SYS_pidfd_getfd, pidfd, holder_fd, 0));
      ::close(pidfd);
      if (dup_fd < 0) {
        return false;
      }

      // Drop the compositor's master and take over for the modeset.
      drmIoctl(dup_fd, DRM_IOCTL_DROP_MASTER, nullptr);
      const int own_fd = ::open(dev_path.c_str(), O_RDWR | O_CLOEXEC);
      bool assigned = false;
      if (own_fd >= 0 && drmIoctl(own_fd, DRM_IOCTL_SET_MASTER, nullptr) == 0) {
        drm_mode_create_dumb create {};
        create.width = mode.hdisplay;
        create.height = mode.vdisplay;
        create.bpp = 32;
        if (drmIoctl(own_fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) == 0) {
          drm_mode_fb_cmd fb_cmd {};
          fb_cmd.width = mode.hdisplay;
          fb_cmd.height = mode.vdisplay;
          fb_cmd.pitch = create.pitch;
          fb_cmd.bpp = 32;
          fb_cmd.depth = 24;
          fb_cmd.handle = create.handle;
          if (drmIoctl(own_fd, DRM_IOCTL_MODE_ADDFB, &fb_cmd) == 0) {
            assigned = drmModeSetCrtc(own_fd, crtc_id, fb_cmd.fb_id, 0, 0, &connector_id, 1, &mode) == 0;
          } else {
            drm_mode_destroy_dumb destroy {};
            destroy.handle = create.handle;
            drmIoctl(own_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
          }
        }
      }

      if (own_fd >= 0) {
        drmIoctl(own_fd, DRM_IOCTL_DROP_MASTER, nullptr);
        ::close(own_fd);
      }
      drmIoctl(dup_fd, DRM_IOCTL_SET_MASTER, nullptr);  // hand master back to the compositor
      ::close(dup_fd);

      if (assigned) {
        BOOST_LOG(info) << "vdd: assigned CRTC "sv << crtc_id << " to "sv << connector;
      } else {
        BOOST_LOG(warning) << "vdd: failed to assign a CRTC to "sv << connector;
      }
      return assigned;
    }
#else
    bool
    force_crtc_assignment(const std::string &dev_path, const std::string &connector) {
      // Built without libdrm no modeset can be attempted, so the caller keeps
      // waiting for the compositor instead of racing it.
      (void) dev_path;
      (void) connector;
      return false;
    }
#endif  // SUNSHINE_BUILD_DRM

#if defined(SUNSHINE_BUILD_DRM)
    /**
     * @brief Whether the named connector has been given an encoder/CRTC by
     *        the compositor. A non-master DRM open is enough to read this.
     */
    bool
    connector_has_crtc(const std::string &card, const std::string &connector) {
      // A connector that is disconnected can still carry an encoder from an
      // earlier forced-on run (nvidia keeps DP-2 "enabled" while nothing is
      // plugged in). That leftover says nothing about whether a compositor
      // can use the output, so it must not be reported as an assignment.
      {
        std::ifstream status_in { "/sys/class/drm/" + card + "-" + connector + "/status" };
        std::string current;
        std::getline(status_in, current);
        if (current != "connected") {
          return false;
        }
      }

      const int fd = open(("/dev/dri/" + card).c_str(), O_RDWR);
      if (fd < 0) {
        return true;  // cannot verify - do not block the caller
      }

      bool has_crtc = false;
      if (drmModeResPtr res = drmModeGetResources(fd)) {
        for (int i = 0; i < res->count_connectors && !has_crtc; ++i) {
          drmModeConnectorPtr conn = drmModeGetConnector(fd, res->connectors[i]);
          if (!conn) {
            continue;
          }
          const std::string name = std::string { kms_connector_prefix(conn->connector_type) } + "-" + std::to_string(conn->connector_type_id);
          if (name == connector && conn->encoder_id) {
            has_crtc = true;
          }
          drmModeFreeConnector(conn);
        }
        drmModeFreeResources(res);
      }
      close(fd);
      return has_crtc;
    }
#else
    bool
    connector_has_crtc(const std::string &card, const std::string &connector) {
      // Without libdrm the CRTC assignment cannot be read back. Report true so
      // the caller does not block a display the compositor may have enabled.
      (void) card;
      (void) connector;
      return true;
    }
#endif  // SUNSHINE_BUILD_DRM

    bool
    connector_status_is(const std::string &status_path, const std::string &value) {
      std::ifstream in { status_path };
      std::string current;
      std::getline(in, current);
      return current == value;
    }

    void
    for_each_connected_physical(const std::string &vd_connector, const std::function<void(const std::string &status_path, const std::string &connector)> &fn) {
      for (const auto &entry : std::filesystem::directory_iterator { "/sys/class/drm" }) {
        const auto name = entry.path().filename().string();
        if (name.rfind("card", 0) != 0 || name.find('-') == std::string::npos) {
          continue;
        }
        const auto status_path = (entry.path() / "status").string();
        const auto connector = connector_name_for_status(status_path);
        if (connector == vd_connector) {
          continue;
        }
        if (connector_status_is(status_path, "connected")) {
          fn(status_path, connector);
        }
      }
    }

    /**
     * @brief Connected physical connectors, in /sys/class/drm enumeration
     *        order — which is exactly what the primary rules must not depend on.
     */
    std::vector<std::string>
    connected_physical_connectors(const std::string &vd_connector) {
      std::vector<std::string> connectors;
      for_each_connected_physical(vd_connector, [&](const auto &, const auto &connector) {
        connectors.push_back(connector);
      });
      return connectors;
    }

    /**
     * @brief The physical connector the compositor currently treats as primary.
     * @details Asks the shared display-device API, so every backend answers:
     *          kscreen priority 1 on KDE, the logical-monitor `primary` flag on
     *          Mutter, the RandR primary output on X11. niri and wlroots have
     *          no primary concept and answer "no" for every connector, which
     *          leaves the plan without a promotion — the compositor's own
     *          choice stays untouched.
     * @return The connector's name, or empty when none of them is primary.
     */
    std::string
    detect_primary_connector(const std::vector<std::string> &physicals) {
      for (const auto &connector : physicals) {
        if (display_device::is_primary_device(connector)) {
          return connector;
        }
      }
      return {};
    }

    /**
     * @brief Emit a primary plan: role primary becomes kscreen priority 1,
     *        role secondary becomes priority 2.
     */
    void
    apply_primary_plan(const std::vector<vdd_primary::hint_t> &plan) {
      for (const auto &hint : plan) {
        hint_primary_output(hint.connector, hint.role == vdd_primary::role_e::primary ? 1 : 2);
      }
    }

    /**
     * @brief Pick the card to host the virtual display: the one hosting the
     *        most connected outputs, falling back to the first card.
     * @return The /sys/class/drm card prefix, e.g. "card1".
     */
    std::string
    card_driver(const std::string &card) {
      std::error_code link_ec;
      const auto driver = fs::read_symlink(fs::path { "/sys/class/drm" } / card / "device" / "driver", link_ec);
      return link_ec ? std::string {} : driver.filename().string();
    }

    std::string
    pick_card() {
      std::string best_card;
      std::size_t best_connected = 0;

      // The wizard's GPU selection (config adapter_name, a kernel driver
      // name like "nvidia") narrows the candidates when it matches a card.
      std::string preferred_driver = config::video.adapter_name;
      preferred_driver.erase(preferred_driver.begin(), std::find_if(preferred_driver.begin(), preferred_driver.end(), [](unsigned char ch) { return !std::isspace(ch); }));
      preferred_driver.erase(std::find_if(preferred_driver.rbegin(), preferred_driver.rend(), [](unsigned char ch) { return !std::isspace(ch); }).base(), preferred_driver.end());
      std::string preferred_card;
      if (!preferred_driver.empty()) {
        for (const auto &entry : fs::directory_iterator { "/sys/class/drm" }) {
          const auto name = entry.path().filename().string();
          if (name.rfind("card", 0) != 0 || name.find('-') != std::string::npos) {
            continue;
          }
          if (card_driver(name) == preferred_driver) {
            preferred_card = name;
            break;
          }
        }
      }

      for (const auto &entry : fs::directory_iterator { "/sys/class/drm" }) {
        const auto name = entry.path().filename().string();
        if (name.rfind("card", 0) != 0 || name.find('-') != std::string::npos) {
          continue;
        }
        if (!preferred_card.empty() && name != preferred_card) {
          continue;
        }

        std::size_t connected = 0;
        for (const auto &conn : fs::directory_iterator { "/sys/class/drm/" + name }) {
          auto conn_name = conn.path().filename().string();
          if (conn_name.rfind(name + "-", 0) != 0) {
            continue;
          }
          std::ifstream status { conn.path() / "status" };
          std::string value;
          std::getline(status, value);
          if (value == "connected") {
            ++connected;
          }
        }

        if (connected > best_connected) {
          best_connected = connected;
          best_card = name;
        }
      }

      std::error_code card_ec;
      if (best_card.empty() && fs::exists("/sys/class/drm/card0", card_ec) && !card_ec) {
        best_card = "card0";
      }
      return best_card;
    }

    /**
     * @brief Locate the debugfs directory backing a card: the PCI name under
     *        /sys/kernel/debug/dri that hosts per-connector overrides.
     */
    std::string
    debugfs_dir_for_card(const std::string &card) {
      std::error_code ec;
      auto device = fs::canonical("/sys/class/drm/" + card + "/device", ec);
      if (ec) {
        return {};
      }

      // Every probe here must use the error_code overloads: without the file
      // capabilities (a plain `./sunshine` run, or a distro that drops them)
      // /sys/kernel/debug is unreadable and the throwing overload would take
      // the whole display backend down with an uncaught filesystem_error.
      const std::string pci_name = device.filename().string();
      if (fs::exists(fs::path { k_debugfs_dri } / pci_name, ec) && !ec) {
        return std::string { k_debugfs_dri } + "/" + pci_name;
      }

      // Some kernels number the debugfs dri entries instead; the connector
      // scan in edid_override_path() covers that layout.
      return {};
    }

    std::string
    edid_override_path(const std::string &debugfs_dir, const std::string &connector) {
      std::error_code ec;
      fs::path direct = fs::path { debugfs_dir } / connector / "edid_override";
      if (fs::exists(direct, ec) && !ec) {
        return direct.string();
      }

      // Fallback: scan every debugfs dri entry for a matching connector dir.
      for (const auto &entry : fs::directory_iterator { k_debugfs_dri, ec }) {
        fs::path candidate = entry.path() / connector / "edid_override";
        if (fs::exists(candidate, ec) && !ec) {
          return candidate.string();
        }
      }
      return {};
    }

    /// Connectors that could host a virtual display, in preference order.
    std::vector<std::string>
    candidate_connectors(const std::string &card) {
      static constexpr std::string_view preferred_types[] = { "DP", "HDMI-A", "HDMI", "eDP", "VGA" };

      std::vector<std::string> candidates;
      for (const auto &type : preferred_types) {
        for (const auto &entry : fs::directory_iterator { "/sys/class/drm" }) {
          const auto name = entry.path().filename().string();
          if (name.rfind(card + "-" + std::string(type) + "-", 0) != 0) {
            continue;
          }

          std::ifstream status { entry.path() / "status" };
          std::string value;
          std::getline(status, value);
          if (value != "disconnected") {
            continue;
          }
          candidates.push_back(name.substr(card.size() + 1));
        }
      }
      return candidates;
    }

    /**
     * @brief Pick a connector for a new virtual display.
     * @param card DRM card to search, e.g. "card1".
     * @param unavailable Connectors that must not be taken: the ones other
     *        virtual displays already own, and physical outputs an exclusive
     *        session switched off (they read as plain "disconnected" in sysfs,
     *        so nothing else can tell them apart from an unplugged screen).
     */
    std::string
    pick_connector(const std::string &card, const std::vector<std::string> &unavailable = {}) {
      return vdd_instances::pick_connector(candidate_connectors(card), unavailable);
    }

    bool
    wait_for_status(const std::string &status_path, const std::string &value, int attempts, std::chrono::milliseconds delay) {
      for (int attempt = 0; attempt < attempts; ++attempt) {
        if (connector_status_is(status_path, value)) {
          return true;
        }
        std::this_thread::sleep_for(delay);
      }
      return connector_status_is(status_path, value);
    }

    /**
     * @brief Apply an EDID to the active connector and force it on. When the
     *        connector is already live with a different EDID, cycle it off
     *        first so the kernel re-reads the override.
     * @details `card` is only used to wake the compositor afterwards: the
     *          connector-level uevent the status write emits is invisible to
     *          KWin, so the card needs its own event (see notify_compositor).
     */
    bool
    apply_edid_and_enable(const std::string &edid_path, const std::string &status_path, const std::string &card, const std::vector<std::uint8_t> &edid) {
      const std::string connector_name = connector_name_for_status(status_path);
      std::string current;
      {
        std::ifstream in { edid_path, std::ios::binary };
        if (in) {
          std::ostringstream buffer;
          buffer << in.rdbuf();
          current = buffer.str();
        }
      }

      const std::string new_content(reinterpret_cast<const char *>(edid.data()), edid.size());
      const bool needs_cycle = connector_status_is(status_path, "connected") && current != new_content;

      if (needs_cycle) {
        write_text_file(status_path, "off");
        wait_for_status(status_path, "disconnected", 10, std::chrono::milliseconds { 200 });
      }

      {
        std::ofstream out { edid_path, std::ios::binary | std::ios::trunc };
        if (!out) {
          BOOST_LOG(error) << "vdd: cannot open EDID override ["sv << edid_path << "]: "sv << strerror(errno);
          return false;
        }
        out.write(reinterpret_cast<const char *>(edid.data()), static_cast<std::streamsize>(edid.size()));
        out.flush();
        if (!out) {
          BOOST_LOG(error) << "vdd: cannot write EDID override ["sv << edid_path << "]"sv;
          return false;
        }
      }

      if (!write_text_file(status_path, "on")) {
        BOOST_LOG(error) << "vdd: cannot force connector on ["sv << status_path << "]: "sv << strerror(errno);
        return false;
      }

      // The kernel now reports the connector as connected, but KWin only
      // re-enumerates connectors when the card node itself reports a change.
      // Wake it before anyone tries to talk to KScreen about the connector.
      notify_compositor(card);

      return wait_for_status(status_path, "connected", 10, std::chrono::milliseconds { 300 });
    }

    /**
     * @brief Adopt a virtual display left live by a previous process.
     *
     * The EDID override and forced connector state survive Sunshine's exit,
     * but the in-memory bookkeeping does not: after a restart nothing
     * remembered the virtual display was ours, so the tray offered "create"
     * while one was already on screen and session teardown skipped it. Scan
     * once for a connected connector carrying our VHD-signature EDID and
     * restore the tracked state (preferred mode parsed back from the EDID).
     * Caller holds state_mutex.
     */
    void
    adopt_orphan_vdd_locked() {
      static bool adoption_attempted = false;
      if (adoption_attempted) {
        return;
      }
      adoption_attempted = true;

      // Reading debugfs needs the file capabilities raised to effective.
      elevated_caps caps;

      const std::uint8_t signature[] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x56, 0x24 };
      std::error_code ec;
      for (const auto &entry : std::filesystem::directory_iterator { "/sys/class/drm", ec }) {
        const auto name = entry.path().filename().string();
        if (name.rfind("card", 0) != 0 || name.find('-') == std::string::npos) {
          continue;
        }
        const std::string status_path = (entry.path() / "status").string();
        if (!connector_status_is(status_path, "connected")) {
          continue;
        }
        const std::string connector = name.substr(name.find('-') + 1);
        const auto edid_path = edid_override_path(debugfs_dir_for_card(name.substr(0, name.find('-'))), connector);
        if (edid_path.empty()) {
          continue;
        }

        std::ifstream in { edid_path, std::ios::binary };
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (content.size() < 72 || std::memcmp(content.data(), signature, sizeof(signature)) != 0) {
          continue;
        }

        // Preferred timing descriptor: first DTD at EDID offset 54. Recover
        // the mode so logging and any later regeneration see real values.
        unsigned int adopted_width = cached_width;
        unsigned int adopted_height = cached_height;
        unsigned int adopted_refresh = cached_refresh_hz;
        const auto byte = [&content](std::size_t i) { return (unsigned int) (std::uint8_t) content[i]; };
        const unsigned int pixel_clock_10khz = byte(54) | (byte(55) << 8);
        const unsigned int hactive = byte(56) | ((byte(58) >> 4) << 8);
        const unsigned int hblank = byte(57) | ((byte(58) & 0x0F) << 8);
        const unsigned int vactive = byte(59) | ((byte(60) >> 4) << 8);
        const unsigned int vblank = byte(61) | ((byte(60) & 0x0F) << 8);
        const unsigned int total = (hactive + hblank) * (vactive + vblank);
        if (pixel_clock_10khz > 0 && total > 0) {
          const auto refresh = (pixel_clock_10khz * 10000u + total / 2u) / total;
          if (hactive >= 64 && hactive <= 8192 &&
              vactive >= 64 && vactive <= 8192 &&
              refresh >= 20 && refresh <= 250) {
            adopted_width = hactive;
            adopted_height = vactive;
            adopted_refresh = refresh;
          }
        }

        // The EDID serial identifies the owning client when the display was
        // created with one (0 = a legacy mode-derived serial, i.e. a display
        // created before per-client identity existed). Adopting it here is what
        // lets that client find its own display again instead of being handed
        // whichever one comes first.
        const auto adopted_serial = vdd_edid::serial_number_of(
          std::vector<std::uint8_t>(content.begin(), content.end()));

        instance_t adopted;
        adopted.card = name.substr(0, name.find('-'));
        adopted.connector = connector;
        adopted.status_path = status_path;
        adopted.edid_path = edid_path;
        adopted.edid_content = content;
        adopted.serial = adopted_serial;
        adopted.width = adopted_width;
        adopted.height = adopted_height;
        adopted.refresh_hz = adopted_refresh;
        instances.push_back(std::move(adopted));

        // One display keeps being *the* selected one, exactly like the single
        // slot this replaces; the others answer to their own client's identity.
        if (!active) {
          load_instance_locked(instances.size() - 1);
        }

        BOOST_LOG(info) << "vdd: adopted live virtual display on "sv << name << " ("sv
                        << adopted_width << "x"sv << adopted_height << "@"sv << adopted_refresh << "Hz)"sv;
        if (adopted_serial != 0) {
          std::ostringstream serial_text;
          serial_text << "0x" << std::hex << std::setw(8) << std::setfill('0') << adopted_serial;
          BOOST_LOG(debug) << "vdd: adopted display carries client serial "sv << serial_text.str();
        }
      }
    }
    /**
     * @brief Mirror the Windows mode list: the full feasible cross product of
     *        the configured resolutions and refresh rates becomes the EDID's
     *        advertised ladder, letting the compositor switch among every
     *        combination without an EDID rewrite. The preferred resolution's
     *        rates land first for slot priority; chained CTA blocks make the
     *        space effectively unbounded.
     * @param settings Mode lists parsed by the shared prepare_vdd_settings()
     *        (same acceptance as the Windows SETMODES list, including the
     *        session mode when one is known).
     * @note Caller holds state_mutex.
     */
    void
    refresh_config_mode_ladder_locked(const VddSettings &settings) {
      active_edid_opts.extra_modes.clear();

      // Highest configured refresh rate first, so the preferred resolution's
      // slots carry the rates a client is most likely to request.
      std::vector<unsigned int> rates = settings.refresh_rates_hz;
      std::sort(rates.begin(), rates.end(), [](unsigned int a, unsigned int b) { return a > b; });

      // Configured resolutions, largest area first.
      std::vector<resolution_t> resolutions = settings.resolution_modes;
      std::stable_sort(resolutions.begin(), resolutions.end(), [](const auto &a, const auto &b) {
        return (unsigned long long) a.width * a.height > (unsigned long long) b.width * b.height;
      });

      std::vector<std::tuple<unsigned int, unsigned int, unsigned int>> ladder;
      const auto push_unique = [&](unsigned int w, unsigned int h, unsigned int fps) {
        if (fps == 0 || !vdd_edid::mode_fits_pixel_clock_limit(w, h, fps)) {
          return;
        }
        if (w == cached_width && h == cached_height && fps == cached_refresh_hz) {
          return;  // the preferred timing already carries it
        }
        const auto mode = std::make_tuple(w, h, fps);
        if (std::find(ladder.begin(), ladder.end(), mode) == ladder.end()) {
          ladder.push_back(mode);
        }
      };

      // The preferred resolution keeps every configured refresh rate.
      for (const auto &fps : rates) {
        push_unique(cached_width, cached_height, fps);
      }
      // Every other resolution contributes every configured refresh rate too.
      for (const auto &res : resolutions) {
        if (res.width == cached_width && res.height == cached_height) {
          continue;
        }
        for (const auto &fps : rates) {
          push_unique(res.width, res.height, fps);
        }
      }
      // Chained CTA blocks scale with the mode list; the cap only guards
      // against pathological config lists.
      if (ladder.size() > 40) {
        ladder.resize(40);
      }
      active_edid_opts.extra_modes = std::move(ladder);
    }

    /**
     * @brief Derive the preferred mode for out-of-session creation from the
     *        configured resolution/refresh lists - the same WebUI-editable
     *        lists that drive the Windows SETMODES mode table: the largest
     *        resolution whose highest configured refresh rate fits the EDID
     *        pixel-clock limit. Falls back to the 1920x1080@60 defaults when
     *        the lists carry nothing usable.
     * @param settings Mode lists parsed by the shared prepare_vdd_settings().
     * @note Caller holds state_mutex.
     */
    void
    apply_configured_preferred_mode_locked(const VddSettings &settings) {
      if (cached_from_session) {
        return;
      }

      std::vector<unsigned int> rates = settings.refresh_rates_hz;
      std::sort(rates.begin(), rates.end(), [](unsigned int a, unsigned int b) { return a > b; });

      std::vector<resolution_t> resolutions = settings.resolution_modes;
      std::stable_sort(resolutions.begin(), resolutions.end(), [](const auto &a, const auto &b) {
        return (unsigned long long) a.width * a.height > (unsigned long long) b.width * b.height;
      });

      for (const auto &res : resolutions) {
        for (const auto &fps : rates) {
          if (vdd_edid::mode_fits_pixel_clock_limit(res.width, res.height, fps)) {
            cached_width = res.width;
            cached_height = res.height;
            cached_refresh_hz = fps;
            return;
          }
        }
      }
    }

    /**
     * @brief Mode lists for the configured resolutions/refresh rates only.
     * @details Used where no session mode is known (creation, live mode
     *          switch); session-aware callers pass their prepared settings.
     */
    VddSettings
    configured_mode_settings() {
      return prepare_vdd_settings(parsed_config_t {});
    }
  }  // namespace

  std::string
  live_virtual_display_connector() {
    std::lock_guard lock { state_mutex };
    if (!active) {
      adopt_orphan_vdd_locked();
    }
    if (active && !active_connector.empty() && connector_status_is(active_status_path, "connected")) {
      return active_connector;
    }

    // Nothing live: a previous process may have died while its exclusive
    // session had the physical outputs switched off, which is recorded on disk
    // exactly because a forced-off connector is indistinguishable from an
    // unplugged one. Restoring here means the screen comes back as soon as
    // Sunshine (or anything querying the virtual display) starts again. No-op
    // once the record is gone.
    restore_offlined_physicals();
    return {};
  }

  std::string
  live_virtual_display_card() {
    std::lock_guard lock { state_mutex };
    // Deliberately no adoption and no restore: the connector accessor owns both
    // side effects, and callers ask for this one second.
    if (active && !active_connector.empty() && !active_card.empty() &&
        connector_status_is(active_status_path, "connected")) {
      return active_card;
    }

    return {};
  }

  std::string
  owned_virtual_display_connector(std::string_view owner) {
    std::lock_guard lock { state_mutex };
    // A display left behind by a previous process is the one an owner with a
    // matching identity should get back, so adopt before looking it up.
    if (instances.empty()) {
      adopt_orphan_vdd_locked();
    }

    const std::size_t index = find_instance_locked(owner);
    if (index == vdd_instances::npos || index >= instances.size()) {
      return {};
    }

    const auto &instance = instances[index];
    // A record whose connector is gone is not a device the caller can configure;
    // reporting it would recreate the stale-name problem this lookup removes.
    if (instance.status_path.empty() || !connector_status_is(instance.status_path, "connected")) {
      return {};
    }

    return instance.connector;
  }

  std::vector<std::string>
  offlined_physical_connectors() {
    std::lock_guard lock { state_mutex };
    return offlined_physical_outputs;
  }

  exec_output_t
  run_logged(const std::string &cmd, std::chrono::milliseconds timeout) {
    exec_output_t result;

    int pipe_fd[2];
    if (pipe(pipe_fd) != 0) {
      BOOST_LOG(error) << "vdd: pipe() failed for ["sv << cmd << "]";
      return result;
    }

    const pid_t pid = fork();
    if (pid < 0) {
      const auto saved_errno = errno;
      close(pipe_fd[0]);
      close(pipe_fd[1]);
      BOOST_LOG(error) << "vdd: fork() failed for ["sv << cmd << "]: "sv << strerror(saved_errno);
      return result;
    }

    if (pid == 0) {
      // Child: never inherit Sunshine's sockets or files into helper
      // processes — a lingering child would keep ports bound after we
      // release them (seen live: a stuck kscreen-doctor pinned port 48020).
      close(pipe_fd[0]);
      dup2(pipe_fd[1], STDOUT_FILENO);
      dup2(pipe_fd[1], STDERR_FILENO);
      close(pipe_fd[1]);

      const int openmax = static_cast<int>(sysconf(_SC_OPEN_MAX));
      for (int fd = STDERR_FILENO + 1; fd < openmax; ++fd) {
        close(fd);
      }

      execl("/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char *>(nullptr));
      _exit(127);
    }

    close(pipe_fd[1]);

    // Read with an overall deadline; a compositor helper can block
    // indefinitely on a wedged Wayland connection.
    constexpr std::size_t kMaxCapturedOutput = 64 * 1024;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    bool timed_out = false;
    char buf[512];
    while (true) {
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      if (remaining.count() <= 0) {
        timed_out = true;
        break;
      }

      pollfd pfd { pipe_fd[0], POLLIN, 0 };
      const int pr = poll(&pfd, 1, static_cast<int>(remaining.count()));
      if (pr < 0) {
        if (errno == EINTR) {
          continue;
        }
        break;
      }
      if (pr == 0) {
        timed_out = true;
        break;
      }

      const auto n = read(pipe_fd[0], buf, sizeof(buf));
      if (n <= 0) {
        break;
      }
      if (result.output.size() < kMaxCapturedOutput) {
        result.output.append(buf, static_cast<std::size_t>(n));
      }
    }
    close(pipe_fd[0]);

    if (timed_out) {
      BOOST_LOG(warning) << "vdd: ["sv << cmd << "] timed out after "sv << timeout.count() << "ms; killing"sv;
      kill(pid, SIGKILL);
    }

    int status = 0;
    waitpid(pid, &status, 0);
    result.exit_code = !timed_out && WIFEXITED(status) ? WEXITSTATUS(status) : -1;

    BOOST_LOG(info) << "vdd: ["sv << cmd << "] exit="sv << result.exit_code
                    << (result.output.empty() ? std::string {} : " output: " + result.output);
    return result;
  }

  const std::chrono::milliseconds kDefaultDebounceInterval { 2000 };

  bool
  is_mode_advertised(const std::string &device_id, const display_mode_t &requested_mode) {
    // The publication being verified belongs to the virtual display: the id the
    // session passes was resolved before the VDD existed (or names the physical
    // screen the client was looking at), so prefer the live VDD connector.
    const std::string vdd_connector = live_virtual_display_connector();
    const std::string output = vdd_connector.empty() ? device_id : vdd_connector;

    // Windows asks the OS for the display's mode list (EnumDisplaySettings).
    // The Wayland analogue is the compositor's list: on KDE it is the display
    // server, so its answer decides whether the mode can be applied at all.
    // An empty list means "no compositor query here" (niri/wlroots/X11), which
    // must not be read as "not advertised" -- those sessions keep the previous
    // answer based on the live connector.
    const auto advertised = platf::kscreen::advertised_modes(output);
    if (advertised.empty()) {
      return !output.empty() && !vdd_connector.empty();
    }

    return std::any_of(advertised.begin(), advertised.end(), [&](const auto &mode) {
      return advertised_mode_matches(mode.width, mode.height, mode.refresh_hz, requested_mode);
    });
  }

  bool
  wait_for_mode_publication(const std::string &device_id, const display_mode_t &requested_mode, std::string_view client_identifier) {
    elevated_caps caps;
    const auto refresh_hz = std::max(1u, (requested_mode.refresh_rate.numerator + requested_mode.refresh_rate.denominator / 2) / requested_mode.refresh_rate.denominator);

    bool applied = true;
    std::string status_path;
    std::string card;
    std::string connector;
    {
      // Only state is touched under the lock; the connector work below spawns
      // processes (kscreen-doctor) and must not hold it.
      std::lock_guard lock { state_mutex };

      // The check has to run against the requesting client's own display: the
      // shared fields describe whichever display was touched last, and reporting
      // *that* connector as published would only move the failure downstream.
      if (!client_identifier.empty()) {
        if (const auto target = vdd_instances::session_mode_target(records_locked(), client_identifier, selected_instance);
            target.kind == vdd_instances::session_mode_target_e::instance) {
          load_instance_locked(target.index);
        }
        else {
          BOOST_LOG(error) << "vdd: client "sv << client_identifier
                           << " has no live virtual display; cannot check whether it published "sv
                           << requested_mode.resolution.width << 'x' << requested_mode.resolution.height
                           << '@' << refresh_hz << "Hz"sv;
          return false;
        }
      }

      cached_width = requested_mode.resolution.width;
      cached_height = requested_mode.resolution.height;
      cached_refresh_hz = refresh_hz;

      if (active) {
        status_path = active_status_path;
        card = active_card;
        connector = connector_name_for_status(active_status_path);

        if (!vdd_edid::mode_fits_pixel_clock_limit(cached_width, cached_height, refresh_hz)) {
          // The EDID's detailed-timing field is 16 bits of 10 kHz, so a faster
          // mode would be written with a saturated clock and advertise a
          // different refresh than the client asked for. Keep the previous,
          // valid EDID and report the failure instead.
          BOOST_LOG(error) << "vdd: requested mode "sv << cached_width << 'x' << cached_height << '@' << refresh_hz
                           << "Hz needs more than the EDID detailed-timing limit ("sv
                           << static_cast<unsigned int>(vdd_edid::kMaxDtdPixelClockHz / 1000000.0)
                           << "MHz); the virtual display cannot advertise it"sv;
          return false;
        }

        // Live mode switch: cycle the connector with an EDID for the new mode.
        const auto edid = vdd_edid::generate_virtual_display_edid(cached_width, cached_height, refresh_hz, active_edid_opts);
        applied = apply_edid_and_enable(active_edid_path, active_status_path, card, edid);
      }
    }

    if (!applied) {
      return false;
    }
    if (connector.empty()) {
      // No live connector to publish into (creation handles its own EDID).
      return true;
    }

    // Same ordering as creation: the status cycle for the new mode handed the
    // compositor a fresh connector event, and its one-shot activation must
    // not be raced with a master steal. The observable compositor gets woken
    // explicitly, because it ignores the connector-level event the cycle
    // emits (see notify_compositor).
    const bool compositor_observable = platf::kscreen::session_supports_kscreen();
    const auto compositor_wait = wait_for_compositor_output(
      connector, card, compositor_observable ? kCompositorSurfaceBudget : std::chrono::milliseconds { 2500 });
    bool compositor_live = compositor_wait.seen;
    if (!compositor_live && !compositor_observable && !connector_has_crtc(card, connector)) {
      force_crtc_assignment("/dev/dri/" + card, connector);
    }
    enable_output_via_compositor(connector);

    if (!wait_for_status(status_path, "connected", 10, std::chrono::milliseconds { 300 })) {
      return false;
    }

    // Windows semantics: the mode list update is asynchronous, so poll until
    // the OS publishes the requested mode and fail the session if it never
    // does. Previously this returned success unconditionally, which turned a
    // missing mode into a silently wrong stream resolution.
    if (is_mode_advertised(device_id, requested_mode)) {
      return true;
    }

    auto poll_delay = kModePublicationInitialPoll;
    const auto deadline = std::chrono::steady_clock::now() + kModePublicationTimeout;
    while (std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::min(poll_delay, std::chrono::milliseconds { 100 }));
      if (is_mode_advertised(device_id, requested_mode)) {
        return true;
      }
      poll_delay = std::min(kModePublicationMaxPoll, poll_delay * 2);
    }

    const auto advertised = platf::kscreen::advertised_modes(device_id);
    if (!advertised.empty()) {
      std::string list;
      for (const auto &mode : advertised) {
        if (!list.empty()) {
          list += ", ";
        }
        list += std::to_string(mode.width) + "x" + std::to_string(mode.height) + "@" + std::to_string(mode.refresh_hz);
      }
      BOOST_LOG(error) << "vdd: " << connector << " does not advertise "sv
                       << requested_mode.resolution.width << 'x' << requested_mode.resolution.height
                       << '@' << refresh_hz << "Hz; published modes: "sv << list;
    }
    else {
      BOOST_LOG(error) << "vdd: " << connector << " did not publish "sv
                       << requested_mode.resolution.width << 'x' << requested_mode.resolution.height
                       << '@' << refresh_hz << "Hz"sv;
    }
    return false;
  }

  vdd_status_t
  get_vdd_status() {
    elevated_caps caps;

    vdd_status_t status;
    // The native path is "installed" when the kernel exposes connector EDID
    // overrides at all. Use the error-code overload: stat may fail with
    // EACCES before the capabilities are proven to work.
    std::error_code ec;
    status.installed = fs::exists(k_debugfs_dri, ec) && !ec;
    status.running = status.installed;
    status.control_available = status.installed;
    status.monitor_active = !live_virtual_display_connector().empty();
    status.problem_code_valid = true;
    status.problem_code = 0;
    status.state = std::string { classify_vdd_state(status.installed, status.running, status.control_available, status.problem_code_valid, status.problem_code) };
    return status;
  }

  bool
  hardware_cursor_export_enabled(std::string value) {
    return value == "1" || value == "true" || value == "on";
  }

  bool
  ensure_hardware_cursor_enabled_for_capture(bool *) {
    // KMS capture reads the cursor plane directly; nothing to enable.
    return true;
  }

  set_vdd_result
  set_vdd_session_mode(const parsed_config_t &config, const VddSettings &settings, std::string_view client_identifier) {
    elevated_caps caps;
    if (!config.resolution || !config.refresh_rate) {
      return set_vdd_result::invalid_config;
    }

    const auto refresh_hz = std::max(1u, (config.refresh_rate->numerator + config.refresh_rate->denominator / 2) / config.refresh_rate->denominator);
    std::lock_guard lock { state_mutex };

    // Resolve the requester's own display before writing anything. With two
    // clients the shared fields describe whichever display was touched last, so
    // a request from the *other* client would otherwise be applied to this
    // client's connector (EDID included) and then saved into its record.
    if (const auto target = vdd_instances::session_mode_target(records_locked(), client_identifier, selected_instance);
        target.kind != vdd_instances::session_mode_target_e::selected) {
      if (target.kind == vdd_instances::session_mode_target_e::instance) {
        load_instance_locked(target.index);
      }
      else {
        // No live display of this client yet: keep the request for creation and
        // leave the view (another client's display) untouched.
        pending_session_modes[std::string { client_identifier }] = pending_mode_t {
          .width = config.resolution->width,
          .height = config.resolution->height,
          .refresh_hz = refresh_hz,
          .settings = settings,
        };
        BOOST_LOG(debug) << "vdd: holding the session mode "sv << config.resolution->width << 'x' << config.resolution->height
                         << '@' << refresh_hz << "Hz for client "sv << client_identifier << " until its display exists"sv;
        return set_vdd_result::ok;
      }
    }

    cached_width = config.resolution->width;
    cached_height = config.resolution->height;
    cached_refresh_hz = refresh_hz;
    cached_from_session = true;
    // Keep the session list for a creation that happens later in this session
    // (Windows SETMODES has the same lifetime: the driver holds it until the
    // monitor is created or updated).
    session_mode_settings = settings;

    if (!active) {
      // The EDID is generated from the cached mode when the display is created
      // (create_vdd_monitor falls back to the configured mode if this one is
      // too fast for a detailed timing to express).
      return set_vdd_result::ok;
    }

    if (!vdd_edid::mode_fits_pixel_clock_limit(cached_width, cached_height, refresh_hz)) {
      BOOST_LOG(error) << "vdd: session mode "sv << cached_width << 'x' << cached_height << '@' << refresh_hz
                       << "Hz needs more than the EDID detailed-timing limit ("sv
                       << static_cast<unsigned int>(vdd_edid::kMaxDtdPixelClockHz / 1000000.0)
                       << "MHz); the live mode list keeps the modes it already advertises"sv;
      return set_vdd_result::failed;
    }

    refresh_config_mode_ladder_locked(settings);
    const auto edid = vdd_edid::generate_virtual_display_edid(cached_width, cached_height, refresh_hz, active_edid_opts);
    return apply_edid_and_enable(active_edid_path, active_status_path, active_card, edid) ? set_vdd_result::ok : set_vdd_result::failed;
  }

  std::string
  generate_client_guid(const std::string &identifier) {
    // Windows hands this GUID to ZakoVDD; Linux has no driver to hand it to,
    // so the same GUID's serial bits go into the connector's EDID override.
    // The derivation is shared so the two platforms cannot disagree about
    // which client a virtual display belongs to.
    return vdd_identity::guid_for_identifier(identifier);
  }

  physical_size_t
  get_client_physical_size(const std::string &client_name) {
    if (client_name.empty()) {
      return {};
    }

    // Size classes come from the canonical shared table (vdd_utils.cpp).
    try {
      pt::ptree clientArray;
      std::stringstream ss(config::get_clients_config());
      pt::read_json(ss, clientArray);

      for (const auto &client : clientArray) {
        if (client.second.get<std::string>("name", "") == client_name) {
          const std::string device_size = client.second.get<std::string>("deviceSize", "medium");
          return client_physical_size_for_class(device_size);
        }
      }
    }
    catch (const std::exception &e) {
      BOOST_LOG(debug) << "Failed to get client physical size: "sv << e.what();
    }

    return {};
  }

  bool
  create_vdd_monitor(const std::string &client_identifier, const hdr_brightness_t &hdr_brightness, const physical_size_t &physical_size) {
    elevated_caps caps;
    std::lock_guard lock { state_mutex };

    // The shared fields are about to describe the *requested* display, so the
    // previous client's view has to be saved into its own record first: that is
    // what keeps two clients' displays from overwriting each other's mode,
    // EDID personalization and HDR metadata.
    store_current_locked();

    // A client that already owns a live virtual display keeps it: its EDID
    // carries that client's identity, luminance and physical size, and the
    // compositor's saved layout refers to it. Rebuilding it would drop the
    // other client's display when only one slot is expected to exist, which is
    // exactly the behaviour this table exists to stop.
    if (const auto owned = find_instance_locked(client_identifier); owned != vdd_instances::npos) {
      if (connector_status_is(instances[owned].status_path, "connected")) {
        load_instance_locked(owned);
        BOOST_LOG(debug) << "vdd: reusing this client's virtual display on "sv << instances[owned].connector;
        return true;
      }

      BOOST_LOG(warning) << "vdd: this client's virtual display on "sv << instances[owned].connector
                         << " is no longer live, recreating it"sv;
      erase_instance_locked(owned);
    }

    // From here on the shared fields describe the *requested* display, so every
    // failure path below has to put the previous client's view back: otherwise
    // the next store_current_locked() saves this failed request into that
    // client's record, replacing its identity with a display that never came up.
    const std::size_t view_selection = selected_instance;
    struct view_restore_t {
      std::size_t selection;
      bool armed { true };
      ~view_restore_t() {
        if (!armed) {
          return;
        }
        if (selection == vdd_instances::npos) {
          clear_view_locked();
        }
        else {
          load_instance_locked(selection);
        }
      }
    } restore_view { view_selection };

    // A client may have asked for its session mode before it had a display, in
    // which case set_vdd_session_mode() held the request instead of writing it
    // into somebody else's view. Adopt it here, before the EDID and the mode
    // ladder are built from the cached mode.
    if (!client_identifier.empty()) {
      if (const auto pending = pending_session_modes.find(client_identifier); pending != pending_session_modes.end()) {
        cached_width = pending->second.width;
        cached_height = pending->second.height;
        cached_refresh_hz = pending->second.refresh_hz;
        cached_from_session = true;
        session_mode_settings = pending->second.settings;
        pending_session_modes.erase(pending);
        BOOST_LOG(debug) << "vdd: adopting the session mode client "sv << client_identifier
                         << " requested before its display existed"sv;
      }
    }

    // Personalization captured at creation, mirroring the Windows
    // CREATEMONITOR payload [max_nits,min_nits,maxFALL][widthCm,heightCm]:
    // the client's reported luminance and physical size are written into the
    // EDID's HDR static metadata and screen-size descriptors. Non-positive
    // values keep the generator's reference defaults; a minimum luminance that
    // would encode to code 0 (undefined) also stays at the default, since the
    // CTA-861-H minimum-luminance field cannot represent sub-0.02 nit values.
    active_edid_opts.width_mm = physical_size.width_cm > 0.0f
                                  ? static_cast<unsigned int>(std::lround(physical_size.width_cm * 10.0f))
                                  : 0;
    active_edid_opts.height_mm = physical_size.height_cm > 0.0f
                                   ? static_cast<unsigned int>(std::lround(physical_size.height_cm * 10.0f))
                                   : 0;
    active_edid_opts.hdr_max_nits = hdr_brightness.max_nits > 0.0f
                                      ? static_cast<int>(std::lround(hdr_brightness.max_nits))
                                      : -1;
    active_edid_opts.hdr_max_full_nits = hdr_brightness.max_full_nits > 0.0f
                                           ? static_cast<int>(std::lround(hdr_brightness.max_full_nits))
                                           : -1;
    active_edid_opts.hdr_min_nits = hdr_brightness.min_nits >= 1.0f
                                      ? static_cast<int>(std::lround(hdr_brightness.min_nits))
                                      : -1;
    // The client identity rides in the EDID serial number, so the compositor
    // treats each client's virtual display as its own monitor and adoption can
    // tell whose connector is live after a restart.
    active_edid_opts.client_identifier = client_identifier;

    const auto settings = session_mode_settings ? *session_mode_settings : configured_mode_settings();
    if (cached_from_session && !vdd_edid::mode_fits_pixel_clock_limit(cached_width, cached_height, cached_refresh_hz)) {
      // A session mode faster than a detailed timing can express must not
      // become the EDID's preferred timing: the field would saturate and the
      // display would advertise a different refresh than the client asked for.
      // Fall back to the configured preferred mode and let the session's mode
      // publication check report the failure.
      BOOST_LOG(error) << "vdd: session mode "sv << cached_width << 'x' << cached_height << '@' << cached_refresh_hz
                       << "Hz needs more than the EDID detailed-timing limit ("sv
                       << static_cast<unsigned int>(vdd_edid::kMaxDtdPixelClockHz / 1000000.0)
                       << "MHz); creating the virtual display with the configured preferred mode instead"sv;
      cached_from_session = false;
    }
    apply_configured_preferred_mode_locked(settings);

    BOOST_LOG(info) << "Creating virtual display " << cached_width << "x" << cached_height << "@" << cached_refresh_hz
                    << "Hz" << (client_identifier.empty() ? std::string {} : " (client: " + client_identifier + ")")
                    << ", EDID personalization: " << active_edid_opts.width_mm << "x" << active_edid_opts.height_mm
                    << "mm, HDR [" << active_edid_opts.hdr_max_nits << "," << active_edid_opts.hdr_min_nits << ","
                    << active_edid_opts.hdr_max_full_nits << "] nits";
    if (const auto client_serial = vdd_identity::serial_for_identifier(client_identifier); client_serial != 0) {
      std::ostringstream serial_text;
      serial_text << "0x" << std::hex << std::setw(8) << std::setfill('0') << client_serial;
      BOOST_LOG(debug) << "vdd: client identity "sv << vdd_identity::guid_for_identifier(client_identifier)
                       << " (EDID serial "sv << serial_text.str() << ")"sv;
    }

    // Reaching this point means no record matched the request: the caller is
    // either unidentified with nothing selected, or a *different* client than
    // the one owning the selected display. Any live display that belongs to
    // somebody else is left alone and a spare connector is taken instead, so
    // that connecting a second client no longer tears down the first one's
    // screen. Nothing to release here — the record stays in the table.
    const std::vector<std::string> unavailable = [] {
      std::vector<std::string> taken = vdd_instances::used_connectors(records_locked());
      for (const auto &offlined : offlined_physical_outputs) {
        taken.push_back(offlined);
      }
      return taken;
    }();

    // Sweep virtual connectors left behind by crashed sessions or older
    // runs: any forced-on connector still carrying our VHD-signature EDID
    // is cleared so it does not accumulate and consume VRAM. Connectors owned
    // by a live record are never swept: they may belong to another client's
    // session, which is still streaming onto them.
    {
      const std::uint8_t signature[] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x56, 0x24 };
      for (const auto &entry : std::filesystem::directory_iterator { "/sys/class/drm" }) {
        const auto name = entry.path().filename().string();
        if (name.rfind("card", 0) != 0 || name.find('-') == std::string::npos) {
          continue;
        }
        const std::string status_path = (entry.path() / "status").string();
        if (!connector_status_is(status_path, "connected")) {
          continue;
        }
        const std::string connector = name.substr(name.find('-') + 1);

        const auto edid_path = edid_override_path(debugfs_dir_for_card(name.substr(0, name.find('-'))), connector);
        if (edid_path.empty()) {
          continue;
        }
        std::ifstream in { edid_path, std::ios::binary };
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (content.size() < sizeof(signature) || std::memcmp(content.data(), signature, sizeof(signature)) != 0) {
          continue;
        }
        if (status_path == active_status_path ||
            std::find(unavailable.begin(), unavailable.end(), connector) != unavailable.end()) {
          continue;
        }

        BOOST_LOG(warning) << "vdd: cleaning stale virtual display on "sv << name;
        write_text_file(edid_path, "");
        write_text_file(status_path, "off");
      }
    }

    const std::string card = pick_card();
    if (card.empty()) {
      BOOST_LOG(error) << "vdd: no DRM card found"sv;
      return false;
    }

    const std::string debugfs_dir = debugfs_dir_for_card(card);
    const std::string connector = pick_connector(card, unavailable);
    if (connector.empty()) {
      BOOST_LOG(error) << "vdd: no spare disconnected connector on "sv << card << " for the virtual display"sv;
      return false;
    }

    auto edid_path = edid_override_path(debugfs_dir, connector);
    if (edid_path.empty()) {
      BOOST_LOG(error) << "vdd: no EDID override node for "sv << connector << " (debugfs mounted?)"sv;
      return false;
    }

    const std::string status_path = "/sys/class/drm/" + card + "-" + connector + "/status";
    refresh_config_mode_ladder_locked(settings);
    const auto edid = vdd_edid::generate_virtual_display_edid(cached_width, cached_height, cached_refresh_hz, active_edid_opts);

    if (!apply_edid_and_enable(edid_path, status_path, card, edid)) {
      BOOST_LOG(error) << "vdd: failed to bring up "sv << card << '-' << connector;
      return false;
    }

    // A forced connector only becomes an output when the compositor re-reads
    // the connector list; the card change event notify_compositor() sends is
    // what triggers that on KWin. The activation is one-shot, so it must not be
    // raced with the master steal below: a SETCRTC taken from under the
    // compositor mid-activation fails its atomic commit and it drops the output
    // for good. Compositor first; the steal only exists for compositors that
    // cannot be observed at all.
    const bool compositor_observable = platf::kscreen::session_supports_kscreen();
    // Re-notification and the generous budget both live inside the wait: a
    // status-forced connector takes seconds to surface while the compositor
    // re-enumerates, and a single lost or coalesced card event used to cost the
    // whole connector.
    auto compositor_wait = wait_for_compositor_output(
      connector, card, compositor_observable ? kCompositorSurfaceBudget : std::chrono::milliseconds { 2500 });
    bool crtc_assigned = connector_has_crtc(card, connector);

    if (!compositor_wait.seen && !compositor_observable && !crtc_assigned) {
      for (int attempt = 0; attempt < 4 && !crtc_assigned; ++attempt) {
        force_crtc_assignment("/dev/dri/" + card, connector);
        enable_output_via_compositor(connector);
        crtc_assigned = connector_has_crtc(card, connector);
        if (!crtc_assigned) {
          std::this_thread::sleep_for(std::chrono::milliseconds { 500 });
        }
      }

      if (crtc_assigned) {
        // The steal may have landed inside the compositor's one-shot
        // activation of this connector event. Recycling the connector hands
        // it a fresh attempt; the EDID override survives the cycle.
        const auto recycled_wait = wait_for_compositor_output(connector, card, std::chrono::milliseconds { 1000 });
        compositor_wait.seen = recycled_wait.seen;
        if (!compositor_wait.seen) {
          BOOST_LOG(warning) << "vdd: recycling "sv << connector
                             << " so the compositor retries its activation"sv;
          write_text_file(status_path, "off");
          wait_for_status(status_path, "disconnected", 10, std::chrono::milliseconds { 200 });
          write_text_file(status_path, "on");
          wait_for_status(status_path, "connected", 10, std::chrono::milliseconds { 300 });
          const auto retry_wait = wait_for_compositor_output(connector, card, std::chrono::milliseconds { 2500 });
          compositor_wait.seen = retry_wait.seen;
        }
      }
    }

    switch (compositor_verdict(compositor_observable, compositor_wait.seen, compositor_wait.probed)) {
      case compositor_verdict_e::live:
        // No-op when the compositor already enabled the output; needed for
        // compositors that surface new outputs disabled.
        enable_output_via_compositor(connector);
        break;

      case compositor_verdict_e::refuse:
        // The compositor answered and still does not list the connector.
        // `connector_has_crtc` is not evidence to the contrary here: a
        // connector left "enabled" while disconnected keeps its encoder from an
        // earlier run, and KScreen cannot address an output it never listed.
        // Returning true would only move the failure to the mode set with a
        // bogus "live" log in front of it; fail where the cause is visible.
        BOOST_LOG(error) << "vdd: compositor never surfaced "sv << connector
                         << "; refusing to create a virtual display it cannot use"sv;
        return false;

      case compositor_verdict_e::unverified:
        if (compositor_observable) {
          // Not one probe got an answer within the whole budget (the compositor
          // is busy, wedged, or the helper keeps timing out). That is not
          // evidence against the connector: the DRM-level state says it is up,
          // so let the capture path decide instead of failing a stream on a
          // missing answer.
          BOOST_LOG(warning) << "vdd: could not get an answer from the compositor about "sv << connector
                             << " within "sv
                             << std::chrono::duration_cast<std::chrono::seconds>(kCompositorSurfaceBudget).count()
                             << "s; continuing with the DRM-level connector state"sv;
        }
        if (crtc_assigned) {
          enable_output_via_compositor(connector);
        }
        else if (!compositor_observable) {
          BOOST_LOG(warning) << "vdd: compositor did not assign a CRTC to "sv << connector << " in time"sv;
        }
        break;
    }

    // Hand the finished display to the record that owns it. `active_edid_opts`
    // and the cached mode already describe this request, and the record is kept
    // in step with them from here on.
    {
      instance_t created;
      created.client_identifier = client_identifier;
      created.serial = vdd_identity::serial_for_identifier(client_identifier);
      created.card = card;
      created.connector = connector;
      created.status_path = status_path;
      created.edid_path = edid_path;
      created.edid_content.assign(reinterpret_cast<const char *>(edid.data()), edid.size());
      created.edid_opts = active_edid_opts;
      created.width = cached_width;
      created.height = cached_height;
      created.refresh_hz = cached_refresh_hz;
      created.from_session = cached_from_session;
      created.session_mode_settings = session_mode_settings;
      instances.push_back(std::move(created));

      selected_instance = instances.size() - 1;
      active = true;
      active_card = card;
      active_connector = connector;
      active_status_path = status_path;
      active_edid_path = edid_path;
      active_edid_content = instances.back().edid_content;
    }

    if (const auto total = vdd_instances::live_count(records_locked()); total > 1) {
      BOOST_LOG(info) << "vdd: "sv << total << " virtual displays are now live, one per client"sv;
    }

    // The view now describes the display that was just created: the rollback
    // would erase exactly that.
    restore_view.armed = false;

    BOOST_LOG(info) << "vdd: virtual display is live on "sv << card << '-' << connector;
    return true;
  }

  bool
  create_vdd_monitor_noninteractive() {
    return create_vdd_monitor("", hdr_brightness_t {}, physical_size_t {});
  }

  bool
  destroy_vdd_monitor(std::string_view client_identifier) {
    elevated_caps caps;
    std::lock_guard lock { state_mutex };
    store_current_locked();

    // A teardown drops whatever this client still had queued: its next session
    // asks for its own mode again, and a stale request would otherwise be
    // adopted by the next creation.
    if (!client_identifier.empty()) {
      pending_session_modes.erase(std::string { client_identifier });
    }

    // Tear down the caller's own display. An unidentified caller (tray,
    // headless teardown) keeps the historical single-slot behaviour and
    // destroys the selected display instead — with one client the two are the
    // same record.
    const std::size_t target = client_identifier.empty()
                                 ? selected_instance
                                 : find_instance_locked(client_identifier);
    if (target == vdd_instances::npos) {
      return true;
    }

    // Everything below acts on the shared view, so the target becomes the view
    // for the duration; erase_instance_locked() then re-selects whatever is
    // still live, leaving another client's session untouched.
    load_instance_locked(target);
    const std::string connector = active_connector;

    write_text_file(active_edid_path, "");
    write_text_file(active_status_path, "off");
    const bool gone = wait_for_status(active_status_path, "disconnected", 10, std::chrono::milliseconds { 200 });
    if (!gone) {
      BOOST_LOG(warning) << "vdd: connector "sv << connector << " did not turn off cleanly"sv;
    }

    erase_instance_locked(target);

    // Physical screens were switched off for an exclusive session; only put
    // them back once the last virtual display is gone, so a client that is
    // still streaming does not get its screen lit back up.
    if (vdd_instances::live_count(records_locked()) == 0) {
      restore_offlined_physicals();
      if (last_prep == parsed_config_t::vdd_prep_e::vdd_as_primary || last_prep == parsed_config_t::vdd_prep_e::vdd_as_secondary) {
        // Give the primary role back to the screen that had it before the
        // virtual display appeared, not to "every physical in turn": the latter
        // left the answer to the enumeration order (upstream 0219abe2 removed
        // the same assumption on Windows). The remembered connector is dropped
        // with the last virtual display, so the next session samples the layout
        // that is actually in front of the user.
        const auto physicals = connected_physical_connectors(connector);
        apply_primary_plan(vdd_primary::secondary_plan(physicals, {}, original_primary_connector));
        original_primary_connector.clear();
      }
    }

    BOOST_LOG(info) << "vdd: virtual display on "sv << connector << " destroyed"sv;
    return gone;
  }

  void
  destroy_vdd_monitor_nolog(std::string_view client_identifier) {
    elevated_caps caps;
    std::lock_guard lock { state_mutex };
    store_current_locked();

    const std::size_t target = client_identifier.empty()
                                 ? selected_instance
                                 : find_instance_locked(client_identifier);
    if (target == vdd_instances::npos) {
      return;
    }

    load_instance_locked(target);
    const std::string connector = active_connector;

    write_text_file(active_edid_path, "");
    write_text_file(active_status_path, "off");
    wait_for_status(active_status_path, "disconnected", 10, std::chrono::milliseconds { 200 });

    erase_instance_locked(target);

    if (vdd_instances::live_count(records_locked()) == 0) {
      restore_offlined_physicals();
    }
  }

  void
  disable_enable_vdd() {
    // Driver-level disable/enable has no native equivalent.
  }

  bool
  toggle_display_power() {
    if (is_display_on()) {
      // The tray has no session behind it: the selected display is the one the
      // user is looking at.
      return destroy_vdd_monitor({});
    }
    return create_vdd_monitor("", hdr_brightness_t {}, physical_size_t {});
  }

  bool
  is_display_on() {
    return !live_virtual_display_connector().empty();
  }

  bool
  set_hdr_state(bool) {
    // The generated EDID advertises HDR statically; there is no runtime toggle.
    return true;
  }

  bool
  ensure_vdd_extended_mode(const std::string &, const std::vector<std::string> &) {
    return true;
  }

  bool
  apply_vdd_prep(const std::string &, parsed_config_t::vdd_prep_e vdd_prep, const boost::optional<device_info_map_t> &) {
    elevated_caps caps;

    // Sample the physical screen that currently holds the primary role, before
    // any hint below moves it: this is the Linux counterpart of the pre-VDD
    // device list upstream 0219abe2 reads on Windows. Two constraints shape
    // where this runs:
    //   * it must happen outside state_mutex — the question goes to the
    //     compositor through the shared display-device API, which enumerates
    //     outputs and can reach back into vdd_utils (is_vdd_connector() ->
    //     enum_available_devices() -> offlined_physical_connectors()), and
    //     state_mutex is not recursive;
    //   * the virtual display's own connector is excluded, so a display that is
    //     primary right now cannot be mistaken for the user's screen.
    // A screen still forced off by an earlier exclusive session reads as
    // disconnected and is therefore not sampled; the plan then promotes nothing
    // rather than guessing. The answer survives until the last virtual display
    // is gone (see destroy_vdd_monitor()).
    std::string primary_sample;
    if (vdd_prep != parsed_config_t::vdd_prep_e::display_off) {
      std::string vd_connector;
      bool needs_sample = false;
      {
        std::lock_guard probe_lock { state_mutex };
        vd_connector = active_connector;
        needs_sample = original_primary_connector.empty();
      }
      if (needs_sample) {
        primary_sample = detect_primary_connector(connected_physical_connectors(vd_connector));
      }
    }

    std::lock_guard lock { state_mutex };
    last_prep = vdd_prep;

    if (!primary_sample.empty()) {
      original_primary_connector = primary_sample;
      BOOST_LOG(info) << "vdd: physical primary before the virtual display is "sv << original_primary_connector;
    }

    if (vdd_prep != parsed_config_t::vdd_prep_e::display_off) {
      // Whatever a previous run switched off for an exclusive session comes
      // back before this one decides its own layout (an exclusive session
      // disables what it needs right below anyway).
      restore_offlined_physicals();
    }

    const std::string vd_connector = active_connector;

    switch (vdd_prep) {
      case parsed_config_t::vdd_prep_e::vdd_as_primary: {
        // Mirrors the Windows topology: VDD first (primary), physicals as
        // extended. The primary hint is desktop-specific (KWin models it as
        // the kscreen priority); unsupported desktops keep the extended
        // layout.
        if (!vd_connector.empty()) {
          hint_primary_output(vd_connector, 1);
          for_each_connected_physical(vd_connector, [](const auto &, const auto &physical) {
            hint_primary_output(physical, 2);
          });
        }
        return true;
      }

      case parsed_config_t::vdd_prep_e::vdd_as_secondary: {
        // Physicals stay primary, VDD extends as secondary. Which physical is
        // primary is not decided here: only the screen that held the role
        // before the virtual display appeared is promoted, and no other
        // physical is promoted after it. The old code handed the role to every
        // physical in turn, so the compositor kept whichever one it saw last --
        // the enumeration-order dependence upstream 0219abe2 removed on
        // Windows ("枚举结果不保证首个设备就是原主屏").
        // Without a virtual display there is nothing to extend, so the role is
        // left exactly as the compositor has it.
        if (!vd_connector.empty()) {
          apply_primary_plan(vdd_primary::secondary_plan(connected_physical_connectors(vd_connector), vd_connector, original_primary_connector));
        }
        return true;
      }

      case parsed_config_t::vdd_prep_e::display_off: {
        // Exclusive mode: ask the compositor to switch the physical outputs
        // off, and never the DRM layer. Writing the sysfs `status` forced the
        // panel off below the compositor, which survives a crash and (on
        // NVIDIA) emits no hotplug to recover from -- the reported "the screen
        // did not come back" failure. The compositor owns the layout, so it is
        // also what puts it back.
        offlined_physical_outputs.clear();
        if (!platf::kscreen::session_supports_kscreen()) {
          BOOST_LOG(warning) << "vdd: exclusive prep cannot switch the physical outputs off in this session "
                                "(no compositor output backend yet); the host screen stays on"sv;
          return true;
        }

        for_each_connected_physical(vd_connector, [&](const auto &, const auto &connector) {
          const auto result = platf::kscreen::run("output." + connector + ".disable", std::chrono::milliseconds { 10'000 });
          // kscreen-doctor exits 0 even when the config application fails
          // ("applying config failed! <compositor reason>" — e.g. KWin
          // refusing to disable the only output it knows about); the text is
          // the only reliable verdict.
          const bool switched_off = result.exit_code == 0 &&
                                    result.output.find("applying config failed") == std::string::npos;
          if (switched_off) {
            offlined_physical_outputs.emplace_back(connector);
            BOOST_LOG(info) << "vdd: display_off prep switched physical output "sv << connector << " off through the compositor"sv;
          }
          else {
            BOOST_LOG(warning) << "vdd: could not switch physical output "sv << connector << " off: "sv << result.output;
          }
        });
        persist_offlined_physicals();
        return true;
      }

      case parsed_config_t::vdd_prep_e::no_operation:
      default:
        // no_operation: keep the current layout untouched. ensure_active is
        // folded here: the virtual display is enabled as part of creation.
        return true;
    }
  }


}  // namespace display_device::vdd_utils
#endif

// ---------------------------------------------------------------------------
// Platform-neutral mode-list helpers: one implementation for both the Windows
// SETMODES path and the Linux EDID mode ladder. Kept outside the platform
// guards so the two backends can never drift apart.
// ---------------------------------------------------------------------------
namespace display_device::vdd_utils {

  bool
  same_resolution(const resolution_t &a, const resolution_t &b) {
    return a.width == b.width && a.height == b.height;
  }

  void
  append_unique_resolution(std::vector<resolution_t> &resolutions, const resolution_t &resolution) {
    if (std::find_if(resolutions.begin(), resolutions.end(), [&](const auto &cached) {
          return same_resolution(cached, resolution);
        }) == resolutions.end()) {
      resolutions.push_back(resolution);
    }
  }

  void
  append_unique_refresh_rate(std::vector<unsigned int> &refresh_rates_hz, unsigned int refresh_hz) {
    if (refresh_hz > 0 && std::find(refresh_rates_hz.begin(), refresh_rates_hz.end(), refresh_hz) == refresh_rates_hz.end()) {
      refresh_rates_hz.push_back(refresh_hz);
    }
  }

  boost::optional<unsigned int>
  rounded_vdd_refresh_hz(double refresh_hz) {
    constexpr auto max_unsigned_refresh_hz = static_cast<double>(std::numeric_limits<unsigned int>::max());
    constexpr auto max_lround_input = static_cast<double>(std::numeric_limits<long>::max());

    if (!std::isfinite(refresh_hz) || refresh_hz <= 0.0 || refresh_hz > std::min(max_unsigned_refresh_hz, max_lround_input)) {
      return {};
    }

    const auto rounded = std::lround(refresh_hz);
    if (rounded <= 0 || static_cast<unsigned long>(rounded) > std::numeric_limits<unsigned int>::max()) {
      return {};
    }

    return static_cast<unsigned int>(rounded);
  }

  boost::optional<unsigned int>
  rounded_refresh_hz(const refresh_rate_t &refresh_rate) {
    if (refresh_rate.denominator == 0) {
      return {};
    }

    const double refresh_hz = static_cast<double>(refresh_rate.numerator) / refresh_rate.denominator;
    return rounded_vdd_refresh_hz(refresh_hz);
  }

  boost::optional<resolution_t>
  parse_vdd_resolution(const std::string &value) {
    std::string trimmed = value;
    boost::algorithm::trim(trimmed);
    if (trimmed.empty()) {
      return {};
    }

    std::stringstream input(trimmed);
    unsigned int width = 0;
    unsigned int height = 0;
    char separator = '\0';
    input >> width >> separator >> height;

    if (!input || !input.eof() || (separator != 'x' && separator != 'X') || width == 0 || height == 0) {
      BOOST_LOG(warning) << "Skipping invalid VDD resolution entry: " << value;
      return {};
    }

    return resolution_t { width, height };
  }

  boost::optional<unsigned int>
  parse_vdd_refresh_hz(const std::string &value) {
    std::string trimmed = value;
    boost::algorithm::trim(trimmed);
    if (trimmed.empty()) {
      return {};
    }

    try {
      std::size_t parsed_len = 0;
      const double refresh_hz = std::stod(trimmed, &parsed_len);
      if (parsed_len != trimmed.size()) {
        BOOST_LOG(warning) << "Skipping invalid VDD refresh-rate entry: " << value;
        return {};
      }

      const auto rounded = rounded_vdd_refresh_hz(refresh_hz);
      if (!rounded) {
        BOOST_LOG(warning) << "Skipping invalid VDD refresh-rate entry: " << value;
        return {};
      }

      return *rounded;
    }
    catch (const std::exception &) {
      BOOST_LOG(warning) << "Skipping invalid VDD refresh-rate entry: " << value;
      return {};
    }
  }

  physical_size_t
  client_physical_size_for_class(const std::string &device_size) {
    // Canonical per-client size classes, 16:9. The values are the ones the
    // Windows side ships (upstream #1207 added "huge" and moved "large" to
    // ~18.4", where 1080p wants 125% scaling; "huge" stays at ~32").
    static const std::unordered_map<std::string, physical_size_t> size_map = {
      { "small", { 13.3f, 7.5f } },  // ~6"
      { "medium", { 34.5f, 19.4f } },  // ~15.6"
      { "large", { 40.7f, 22.9f } },  // ~18.4"
      { "huge", { 70.8f, 39.8f } },  // ~32"
    };

    const auto it = size_map.find(device_size);
    return it != size_map.end() ? it->second : size_map.at("medium");
  }

  VddSettings
  prepare_vdd_settings(const parsed_config_t &config) {
    std::vector<resolution_t> resolution_modes;
    std::vector<unsigned int> refresh_rates_hz;

    for (const auto &res : config::nvhttp.resolutions) {
      if (const auto parsed_resolution = parse_vdd_resolution(res)) {
        append_unique_resolution(resolution_modes, *parsed_resolution);
      }
    }

    for (const auto &fps : config::nvhttp.fps) {
      if (const auto parsed_refresh_hz = parse_vdd_refresh_hz(fps)) {
        append_unique_refresh_rate(refresh_rates_hz, *parsed_refresh_hz);
      }
    }

    if (config.resolution) {
      append_unique_resolution(resolution_modes, *config.resolution);
    }
    if (config.refresh_rate) {
      if (const auto session_refresh_hz = rounded_refresh_hz(*config.refresh_rate)) {
        append_unique_refresh_rate(refresh_rates_hz, *session_refresh_hz);
      }
    }

    return { std::move(resolution_modes), std::move(refresh_rates_hz) };
  }

}  // namespace display_device::vdd_utils
