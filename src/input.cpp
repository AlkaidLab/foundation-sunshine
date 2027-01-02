/**
 * @file src/input.cpp
 * @brief Definitions for gamepad, keyboard, and mouse input handling.
 */
// define uint32_t for <moonlight-common-c/src/Input.h>
#include <cstdint>
extern "C" {
#include <moonlight-common-c/src/Input.h>
#include <moonlight-common-c/src/Limelight.h>
}

#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cmath>
#include <list>
#include <thread>
#include <unordered_map>

#include "config.h"
#include "display_device/session.h"
#include "display_device/vdd_utils.h"
#include "globals.h"
#include "ds5/arrival_policy.h"
#include "input.h"
#include "ds5/control_extension.h"
#include "text_context/bridge.h"
#include "input_activity.h"
#include "logging.h"
#include "pen_barrel_roll.h"
#include "platform/common.h"
#include "src/ds5/touchpad_mapper.h"
#include "src/ds5/tuning_runtime.h"
#include "text_context/bridge.h"
#include "thread_pool.h"
#include "tray/tray_state.h"
#include "utility.h"

#include <boost/endian/buffers.hpp>

// Win32 WHEEL_DELTA constant
#ifndef WHEEL_DELTA
  #define WHEEL_DELTA 120
#endif

using namespace std::literals;
namespace input {

  constexpr auto MAX_GAMEPADS = std::min((std::size_t) platf::MAX_GAMEPADS, sizeof(std::int16_t) * 8);
#define DISABLE_LEFT_BUTTON_DELAY ((thread_pool_util::ThreadPool::task_id_t) 0x01)
#define ENABLE_LEFT_BUTTON_DELAY nullptr

  constexpr auto VKEY_SHIFT = 0x10;
  constexpr auto VKEY_LSHIFT = 0xA0;
  constexpr auto VKEY_RSHIFT = 0xA1;
  constexpr auto VKEY_CONTROL = 0x11;
  constexpr auto VKEY_LCONTROL = 0xA2;
  constexpr auto VKEY_RCONTROL = 0xA3;
  constexpr auto VKEY_MENU = 0x12;
  constexpr auto VKEY_LMENU = 0xA4;
  constexpr auto VKEY_RMENU = 0xA5;
  constexpr auto VKEY_LWIN = 0x5B;
  constexpr auto VKEY_RWIN = 0x5C;

  enum class button_state_e {
    NONE,  ///< No button state
    DOWN,  ///< Button is down
    UP  ///< Button is up
  };

  template <std::size_t N>
  int
  alloc_id(std::bitset<N> &gamepad_mask) {
    for (int x = 0; x < gamepad_mask.size(); ++x) {
      if (!gamepad_mask[x]) {
        gamepad_mask[x] = true;
        return x;
      }
    }

    return -1;
  }

  template <std::size_t N>
  void
  free_id(std::bitset<N> &gamepad_mask, int id) {
    gamepad_mask[id] = false;
  }

  typedef uint32_t key_press_id_t;
  key_press_id_t
  make_kpid(uint16_t vk, uint8_t flags) {
    return (key_press_id_t) vk << 8 | flags;
  }
  uint16_t
  vk_from_kpid(key_press_id_t kpid) {
    return kpid >> 8;
  }
  uint8_t
  flags_from_kpid(key_press_id_t kpid) {
    return kpid & 0xFF;
  }

  /**
   * @brief Convert a little-endian netfloat to a native endianness float.
   * @param f Netfloat value.
   * @return The native endianness float value.
   */
  float
  from_netfloat(netfloat f) {
    return boost::endian::endian_load<float, sizeof(float), boost::endian::order::little>(f);
  }

  /**
   * @brief Convert a little-endian netfloat to a native endianness float and clamps it.
   * @param f Netfloat value.
   * @param min The minimium value for clamping.
   * @param max The maximum value for clamping.
   * @return Clamped native endianess float value.
   */
  float
  from_clamped_netfloat(netfloat f, float min, float max) {
    return std::clamp(from_netfloat(f), min, max);
  }

#ifdef SUNSHINE_TESTS
  std::function<void(const testing::keyboard_event_t &)> &
  keyboard_sink() {
    static std::function<void(const testing::keyboard_event_t &)> sink;
    return sink;
  }

  static std::function<void(int, bool)> mouse_button_sink;
#endif

  static task_pool_util::TaskPool::task_id_t key_press_repeat_id {};
  static std::unordered_map<key_press_id_t, bool> key_press {};
  // Moonlight button IDs run from BUTTON_LEFT (1) through BUTTON_X2 (5). Slot 0 is unused.
  static std::array<std::uint8_t, BUTTON_X2 + 1> mouse_press {};

  static platf::input_t platf_input;
  static std::bitset<platf::MAX_GAMEPADS> gamepadMask {};

  void
  free_gamepad(platf::input_t &platf_input, int id) {
    platf::gamepad_update(platf_input, id, platf::gamepad_state_t {});
    platf::free_gamepad(platf_input, id);

    free_id(gamepadMask, id);
  }
  struct gamepad_t {
    gamepad_t():
        gamepad_state {}, back_timeout_id {}, id { -1 }, back_button_state { button_state_e::NONE } {}
    ~gamepad_t() {
      reset_state();
      ds5 = false;
      if (id >= 0) {
        task_pool.push([id = this->id]() {
          free_gamepad(platf_input, id);
        });
      }
    }

    std::atomic_bool ds5 { false };

    /// Whether the pad was created by an arrival packet, and with what. A pad made by a
    /// multi-controller packet has no metadata and is replaced by the real arrival.
    bool from_arrival { false };
    ds5::arrival::meta_t arrival_meta {};

    platf::gamepad_state_t gamepad_state;

    thread_pool_util::ThreadPool::task_id_t back_timeout_id;
    thread_pool_util::ThreadPool::task_id_t home_release_timeout_id {};
    std::uint64_t generation {};
    std::uint64_t home_press_generation {};
    bool client_home_pressed = false;

    int id;

    // When emulating the HOME button, we may need to artificially release the back button.
    // Afterwards, the gamepad state on sunshine won't match the state on Moonlight.
    // To prevent Sunshine from sending erroneous input data to the active application,
    // Sunshine forces the button to be in a specific state until the gamepad state matches that of
    // Moonlight once more.
    button_state_e back_button_state;

    void
    reset_state() {
      ++generation;
      task_pool.cancel(back_timeout_id);
      task_pool.cancel(home_release_timeout_id);
      back_timeout_id = nullptr;
      home_release_timeout_id = nullptr;
      gamepad_state = {};
      client_home_pressed = false;
      back_button_state = button_state_e::NONE;
    }
  };

  struct modifier_state_t {
    [[nodiscard]] bool
    any_pressed() const {
      return generic_pressed || left_pressed || right_pressed;
    }

    bool generic_pressed = false;
    bool left_pressed = false;
    bool right_pressed = false;
  };

  struct input_t {
    enum shortkey_e {
      CTRL = 0x1,  ///< Control key
      ALT = 0x2,  ///< Alt key
      SHIFT = 0x4,  ///< Shift key
      SHORTCUT = CTRL | ALT | SHIFT  ///< Shortcut combination
    };

    input_t(
      safe::mail_raw_t::event_t<input::touch_port_t> touch_port_event,
      platf::feedback_queue_t feedback_queue,
      safe::mail_raw_t::event_t<std::chrono::steady_clock::time_point> input_activity_event,
      std::uint64_t session_id,
      std::string client_gamepad,
      std::function<void()> on_pen_barrel_roll = {}):
        shortcutFlags {},
        gamepads(MAX_GAMEPADS),
#ifdef SUNSHINE_TESTS
        client_context {},
#else
        client_context { platf::allocate_client_input_context(platf_input) },
#endif
        touch_port_event { std::move(touch_port_event) },
        feedback_queue { std::move(feedback_queue) },
        input_activity_event { std::move(input_activity_event) },
        session_id { session_id },
        client_gamepad { std::move(client_gamepad) },
        on_pen_barrel_roll { std::move(on_pen_barrel_roll) },
        mouse_left_button_timeout {},
        touch_port { { 0, 0, 0, 0 }, 0, 0, 0, 0, 0, 0, 0.0f, 0.0f, 1.0f },
        accumulated_vscroll_delta {},
        accumulated_hscroll_delta {} {
    }

    // Keep track of alt+ctrl+shift key combo
    int shortcutFlags;
    modifier_state_t shift_keys;
    modifier_state_t control_keys;
    modifier_state_t alt_keys;

    std::vector<gamepad_t> gamepads;
    std::array<ds5::tuning::runtime::touchpad_pointer_t, MAX_GAMEPADS> touchpad_pointer;
    std::array<bool, MAX_GAMEPADS> precision_touchpad_button {};
    std::array<bool, MAX_GAMEPADS> precision_touchpad_active {};
    std::array<std::uint32_t, MAX_GAMEPADS> precision_touchpad_pointer {};
    std::array<float, MAX_GAMEPADS> precision_touchpad_x {};
    std::array<float, MAX_GAMEPADS> precision_touchpad_y {};
    activity::tracker_t activity_tracker;
    pen_wire::roll_probe_t pen_roll_probe;
    bool input_stopped = false;
    std::chrono::steady_clock::time_point next_invalid_pen_warning {};
    std::unique_ptr<platf::client_input_t> client_context;

    safe::mail_raw_t::event_t<input::touch_port_t> touch_port_event;
    platf::feedback_queue_t feedback_queue;
    safe::mail_raw_t::event_t<std::chrono::steady_clock::time_point> input_activity_event;
    std::uint64_t session_id;
    std::string client_gamepad;
    std::function<void()> on_pen_barrel_roll;
    bool pen_barrel_roll_reported {};

    std::list<std::vector<uint8_t>> input_queue;
    std::mutex input_queue_lock;

    thread_pool_util::ThreadPool::task_id_t mouse_left_button_timeout;

    input::touch_port_t touch_port;

    int32_t accumulated_vscroll_delta;
    int32_t accumulated_hscroll_delta;

    std::array<std::chrono::steady_clock::time_point, MAX_GAMEPADS> last_unallocated_controller_log {};
    std::array<std::chrono::steady_clock::time_point, MAX_GAMEPADS> last_arrival_log {};
    std::array<unsigned, MAX_GAMEPADS> arrival_suppressed {};

    /** @brief Latest headset and microphone facts per controller, kept until the controller exists. */
    struct ds5_status_cache_t {
      std::uint32_t valid_mask {};
      std::uint8_t headset_present {};
      std::uint8_t microphone_present {};
      std::uint8_t microphone_muted {};
    };
    std::array<ds5_status_cache_t, MAX_GAMEPADS> ds5_status {};

    /**
     * 每个手柄槽位的只读事实（会话 API 回复用）。输入线程在分配/释放时持
     * pad_facts_lock 写入，配置 API 经 input::pad_summary 读取。
     */
    std::array<platf::gamepad_selection::pad_facts_t, MAX_GAMEPADS> pad_facts {};
    std::mutex pad_facts_lock;
  };

  constexpr auto CONTROLLER_WARNING_INTERVAL = 5s;

  /** 槽位事实只由输入线程写入；越界编号（不可能出现）保持原样。 */
  void
  set_pad_facts(input_t &input, int controller_number, platf::gamepad_selection::pad_facts_t facts) {
    if (controller_number < 0 || controller_number >= static_cast<int>(input.pad_facts.size())) {
      return;
    }
    std::lock_guard lock(input.pad_facts_lock);
    input.pad_facts[controller_number] = facts;
  }

  /**
   * @brief 记录手柄未分配的告警，并按控制器编号限频。
   * @param input 当前会话的输入上下文。
   * @param controller_number 客户端上报的控制器编号。
   */
  void
  log_unallocated_controller(input_t &input, int controller_number) {
    if (controller_number < 0 || controller_number >= static_cast<int>(input.last_unallocated_controller_log.size())) {
      return;
    }

    const auto now = std::chrono::steady_clock::now();
    auto &last_log = input.last_unallocated_controller_log[controller_number];
    if (last_log != std::chrono::steady_clock::time_point {} && now - last_log < CONTROLLER_WARNING_INTERVAL) {
      return;
    }

    last_log = now;
    BOOST_LOG(warning) << "ControllerNumber ["sv << controller_number << "] not allocated"sv;
  }

  bool
  has_ds5_gamepad(const std::shared_ptr<input_t> &input) {
    if (!input) {
      return false;
    }

    for (const auto &gamepad : input->gamepads) {
      if (gamepad.ds5.load(std::memory_order_relaxed)) {
        return true;
      }
    }
    return false;
  }

  platf::gamepad_selection::pad_facts_t
  pad_summary(const std::shared_ptr<input_t> &input) {
    if (!input) {
      return {};
    }
    std::lock_guard lock(input->pad_facts_lock);
    return platf::gamepad_selection::summarize_pads(input->pad_facts.data(), input->pad_facts.size());
  }

  bool
  has_ds5_audio_haptics(const std::shared_ptr<input_t> &input) {
    if (!input) {
      return false;
    }

    for (const auto &gamepad : input->gamepads) {
      if (gamepad.ds5.load(std::memory_order_relaxed) &&
          platf::gamepad_has_ds5_audio_haptics(platf_input)) {
        return true;
      }
    }
    return false;
  }

  /**
   * @brief Hand the cached headset and microphone facts of a controller to its virtual device.
   * @param input The session input context.
   * @param controller The wire controller number.
   */
  void
  apply_cached_ds5_status(input_t &input, std::size_t controller) {
    if (controller >= input.gamepads.size()) {
      return;
    }
    const auto &gamepad = input.gamepads[controller];
    const auto &cache = input.ds5_status[controller];
    if (gamepad.id < 0 || !gamepad.ds5.load(std::memory_order_relaxed) || cache.valid_mask == 0) {
      return;
    }
    platf::gamepad_ds5_status_t status {
      { gamepad.id, static_cast<std::uint8_t>(controller) },
      cache.valid_mask,
      cache.headset_present,
      cache.microphone_present,
      cache.microphone_muted,
    };
    platf::gamepad_ds5_status(platf_input, status);
  }

  void
  ds5_input_status(const std::shared_ptr<input_t> &input, std::uint16_t controller, std::uint32_t valid_mask,
    std::uint8_t headset_present, std::uint8_t microphone_present, std::uint8_t microphone_muted) {
    if (!input || controller >= input->gamepads.size()) {
      return;
    }
    auto &cache = input->ds5_status[controller];
    namespace ext = ::ds5::control_extension;
    if (valid_mask & ext::in_headset) cache.headset_present = headset_present;
    if (valid_mask & ext::in_microphone) cache.microphone_present = microphone_present;
    if (valid_mask & ext::in_mic_muted) cache.microphone_muted = microphone_muted;
    cache.valid_mask |= valid_mask & ext::in_known;
    apply_cached_ds5_status(*input, controller);
  }

  /**
   * @brief Apply shortcut based on VKEY
   * @param keyCode The VKEY code
   * @return 0 if no shortcut applied, > 0 if shortcut applied.
   */
  inline int
  apply_shortcut(short keyCode) {
    constexpr auto SUNSHINE_VK_F1 = 0x70;
    constexpr auto SUNSHINE_VK_F13 = 0x7C;

    BOOST_LOG(debug) << "Apply Shortcut: 0x"sv << util::hex((std::uint8_t) keyCode).to_string_view();

    if (keyCode >= SUNSHINE_VK_F1 && keyCode <= SUNSHINE_VK_F13) {
      mail::man->event<int>(mail::switch_display)->raise(keyCode - SUNSHINE_VK_F1);
      return 1;
    }

    switch (keyCode) {
      case 0x4E /* VKEY_N */:
        display_cursor = !display_cursor;
        return 1;
      case 0x56 /* VKEY_V */:
        if (!display_device::vdd_utils::get_vdd_status().is_usable()) {
          tray_state::set_notification(
            "Virtual display driver unavailable",
            "ZakoVDD is missing or unhealthy. Click to open VDD settings and install or repair the bundled driver.",
            "default",
            "open_vdd_settings");
          return 1;
        }
        display_device::session_t::get().toggle_display_power();
        return 1;
    }

    return 0;
  }

  void
  print(PNV_REL_MOUSE_MOVE_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin relative mouse move packet--"sv << std::endl
      << "deltaX ["sv << util::endian::big(packet->deltaX) << ']' << std::endl
      << "deltaY ["sv << util::endian::big(packet->deltaY) << ']' << std::endl
      << "--end relative mouse move packet--"sv;
  }

  void
  print(PNV_ABS_MOUSE_MOVE_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin absolute mouse move packet--"sv << std::endl
      << "x      ["sv << util::endian::big(packet->x) << ']' << std::endl
      << "y      ["sv << util::endian::big(packet->y) << ']' << std::endl
      << "width  ["sv << util::endian::big(packet->width) << ']' << std::endl
      << "height ["sv << util::endian::big(packet->height) << ']' << std::endl
      << "--end absolute mouse move packet--"sv;
  }

  void
  print(PNV_MOUSE_BUTTON_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin mouse button packet--"sv << std::endl
      << "action ["sv << util::hex(packet->header.magic).to_string_view() << ']' << std::endl
      << "button ["sv << util::hex(packet->button).to_string_view() << ']' << std::endl
      << "--end mouse button packet--"sv;
  }

  void
  print(PNV_SCROLL_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin mouse scroll packet--"sv << std::endl
      << "scrollAmt1 ["sv << util::endian::big(packet->scrollAmt1) << ']' << std::endl
      << "--end mouse scroll packet--"sv;
  }

  void
  print(PSS_HSCROLL_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin mouse hscroll packet--"sv << std::endl
      << "scrollAmount ["sv << util::endian::big(packet->scrollAmount) << ']' << std::endl
      << "--end mouse hscroll packet--"sv;
  }

  void
  print(PNV_KEYBOARD_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin keyboard packet--"sv << std::endl
      << "keyAction ["sv << util::hex(packet->header.magic).to_string_view() << ']' << std::endl
      << "keyCode ["sv << util::hex(packet->keyCode).to_string_view() << ']' << std::endl
      << "modifiers ["sv << util::hex(packet->modifiers).to_string_view() << ']' << std::endl
      << "flags ["sv << util::hex(packet->flags).to_string_view() << ']' << std::endl
      << "--end keyboard packet--"sv;
  }

  void
  print(PNV_UNICODE_PACKET packet) {
    std::string text(packet->text, util::endian::big(packet->header.size) - sizeof(packet->header.magic));
    BOOST_LOG(debug)
      << "--begin unicode packet--"sv << std::endl
      << "text ["sv << text << ']' << std::endl
      << "--end unicode packet--"sv;
  }

  void
  print(PNV_MULTI_CONTROLLER_PACKET packet) {
    // Moonlight spams controller packet even when not necessary
    BOOST_LOG(verbose)
      << "--begin controller packet--"sv << std::endl
      << "controllerNumber ["sv << packet->controllerNumber << ']' << std::endl
      << "activeGamepadMask ["sv << util::hex(packet->activeGamepadMask).to_string_view() << ']' << std::endl
      << "buttonFlags ["sv << util::hex((uint32_t) packet->buttonFlags | (packet->buttonFlags2 << 16)).to_string_view() << ']' << std::endl
      << "leftTrigger ["sv << util::hex(packet->leftTrigger).to_string_view() << ']' << std::endl
      << "rightTrigger ["sv << util::hex(packet->rightTrigger).to_string_view() << ']' << std::endl
      << "leftStickX ["sv << packet->leftStickX << ']' << std::endl
      << "leftStickY ["sv << packet->leftStickY << ']' << std::endl
      << "rightStickX ["sv << packet->rightStickX << ']' << std::endl
      << "rightStickY ["sv << packet->rightStickY << ']' << std::endl
      << "--end controller packet--"sv;
  }

  /**
   * @brief Prints a touch packet.
   * @param packet The touch packet.
   */
  void
  print(PSS_TOUCH_PACKET packet) {
    BOOST_LOG(debug)
      << "Touch packet: "sv
      << "eventType ["sv << util::hex(packet->eventType).to_string_view() << "], "sv
      << "pointerId ["sv << util::hex(packet->pointerId).to_string_view() << "], "sv
      << "x ["sv << from_netfloat(packet->x) << "], "sv
      << "y ["sv << from_netfloat(packet->y) << "], "sv
      << "pressureOrDistance ["sv << from_netfloat(packet->pressureOrDistance) << "], "sv
      << "contactAreaMajor ["sv << from_netfloat(packet->contactAreaMajor) << "], "sv
      << "contactAreaMinor ["sv << from_netfloat(packet->contactAreaMinor) << "], "sv
      << "rotation ["sv << (uint32_t) packet->rotation << ']';
  }

  /**
   * @brief Prints a touchpad packet.
   * @param packet The touchpad packet.
   */
  void
  print(PSS_TOUCHPAD_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin touchpad packet--"sv << std::endl
      << "eventType ["sv << util::hex(packet->eventType).to_string_view() << ']' << std::endl
      << "buttonState ["sv << util::hex(packet->buttonState).to_string_view() << ']' << std::endl
      << "pointerId ["sv << util::hex(packet->pointerId).to_string_view() << ']' << std::endl
      << "x ["sv << from_netfloat(packet->x) << ']' << std::endl
      << "y ["sv << from_netfloat(packet->y) << ']' << std::endl
      << "pressure ["sv << from_netfloat(packet->pressure) << ']' << std::endl
      << "contactAreaMajor ["sv << from_netfloat(packet->contactAreaMajor) << ']' << std::endl
      << "contactAreaMinor ["sv << from_netfloat(packet->contactAreaMinor) << ']' << std::endl
      << "rotation ["sv << (uint32_t) packet->rotation << ']' << std::endl
      << "deviceWidthMm ["sv << util::endian::little(packet->deviceWidthMm) << ']' << std::endl
      << "deviceHeightMm ["sv << util::endian::little(packet->deviceHeightMm) << ']' << std::endl
      << "--end touchpad packet--"sv;
  }

  /**
   * @brief Converts a little-endian uint16 touchpad frame coordinate to a normalized float.
   * @param value The little-endian uint16 value carried in a touchpad frame contact.
   * @return The normalized value in the range [0.0, 1.0].
   */
  float
  from_touchpad_frame_uint16(std::uint16_t value) {
    return util::endian::little(value) / 65535.0f;
  }

  /**
   * @brief Prints a touchpad frame packet.
   * @param packet The touchpad frame packet.
   */
  void
  print(PSS_TOUCHPAD_FRAME_PACKET packet) {
    auto contact_count = packet->contactCount;
    if (contact_count > SS_TOUCHPAD_FRAME_MAX_CONTACTS) {
      contact_count = SS_TOUCHPAD_FRAME_MAX_CONTACTS;
    }

    BOOST_LOG(debug)
      << "--begin touchpad frame packet--"sv << std::endl
      << "contactCount ["sv << (uint32_t) packet->contactCount << ']' << std::endl
      << "buttonState ["sv << util::hex(packet->buttonState).to_string_view() << ']' << std::endl
      << "rotation ["sv << (uint32_t) packet->rotation << ']' << std::endl
      << "deviceWidthMm ["sv << util::endian::little(packet->deviceWidthMm) << ']' << std::endl
      << "deviceHeightMm ["sv << util::endian::little(packet->deviceHeightMm) << ']';

    for (std::uint8_t i = 0; i < contact_count; i++) {
      BOOST_LOG(debug)
        << "contact ["sv << (uint32_t) i << "] eventType ["sv << util::hex(packet->contacts[i].eventType).to_string_view() << ']'
        << " pointerId ["sv << util::hex(packet->contacts[i].pointerId).to_string_view() << ']'
        << " x ["sv << from_touchpad_frame_uint16(packet->contacts[i].x) << ']'
        << " y ["sv << from_touchpad_frame_uint16(packet->contacts[i].y) << ']'
        << " pressure ["sv << from_touchpad_frame_uint16(packet->contacts[i].pressure) << ']';
    }

    BOOST_LOG(debug) << "--end touchpad frame packet--"sv;
  }

  /**
   * @brief Prints a pen packet.
   * @param packet The pen packet.
   */
  void
  print(PSS_PEN_PACKET packet) {
    BOOST_LOG(debug)
      << "Pen packet: "sv
      << "eventType ["sv << util::hex(packet->eventType).to_string_view() << "], "sv
      << "toolType ["sv << util::hex(packet->toolType).to_string_view() << "], "sv
      << "penButtons ["sv << util::hex(packet->penButtons).to_string_view() << "], "sv
      << "x ["sv << from_netfloat(packet->x) << "], "sv
      << "y ["sv << from_netfloat(packet->y) << "], "sv
      << "pressureOrDistance ["sv << from_netfloat(packet->pressureOrDistance) << "], "sv
      << "contactAreaMajor ["sv << from_netfloat(packet->contactAreaMajor) << "], "sv
      << "contactAreaMinor ["sv << from_netfloat(packet->contactAreaMinor) << "], "sv
      << "rotation ["sv << (uint32_t) packet->rotation << "], "sv
      << "tilt ["sv << (uint32_t) packet->tilt << ']';
  }

  /**
   * @brief Prints a controller arrival packet.
   * @param packet The controller arrival packet.
   */
  void
  print(PSS_CONTROLLER_ARRIVAL_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin controller arrival packet--"sv << std::endl
      << "controllerNumber ["sv << (uint32_t) packet->controllerNumber << ']' << std::endl
      << "type ["sv << util::hex(packet->type).to_string_view() << ']' << std::endl
      << "capabilities ["sv << util::hex(packet->capabilities).to_string_view() << ']' << std::endl
      << "supportedButtonFlags ["sv << util::hex(packet->supportedButtonFlags).to_string_view() << ']' << std::endl
      << "--end controller arrival packet--"sv;
  }

  /**
   * @brief Prints a controller touch packet.
   * @param packet The controller touch packet.
   */
  void
  print(PSS_CONTROLLER_TOUCH_PACKET packet) {
    BOOST_LOG(debug)
      << "--begin controller touch packet--"sv << std::endl
      << "controllerNumber ["sv << (uint32_t) packet->controllerNumber << ']' << std::endl
      << "eventType ["sv << util::hex(packet->eventType).to_string_view() << ']' << std::endl
      << "pointerId ["sv << util::hex(packet->pointerId).to_string_view() << ']' << std::endl
      << "x ["sv << from_netfloat(packet->x) << ']' << std::endl
      << "y ["sv << from_netfloat(packet->y) << ']' << std::endl
      << "pressure ["sv << from_netfloat(packet->pressure) << ']' << std::endl
      << "--end controller touch packet--"sv;
  }

  /**
   * @brief Prints a controller motion packet.
   * @param packet The controller motion packet.
   */
  void
  print(PSS_CONTROLLER_MOTION_PACKET packet) {
    BOOST_LOG(verbose)
      << "--begin controller motion packet--"sv << std::endl
      << "controllerNumber ["sv << util::hex(packet->controllerNumber).to_string_view() << ']' << std::endl
      << "motionType ["sv << util::hex(packet->motionType).to_string_view() << ']' << std::endl
      << "x ["sv << from_netfloat(packet->x) << ']' << std::endl
      << "y ["sv << from_netfloat(packet->y) << ']' << std::endl
      << "z ["sv << from_netfloat(packet->z) << ']' << std::endl
      << "--end controller motion packet--"sv;
  }

  /**
   * @brief Prints a controller battery packet.
   * @param packet The controller battery packet.
   */
  void
  print(PSS_CONTROLLER_BATTERY_PACKET packet) {
    BOOST_LOG(verbose)
      << "--begin controller battery packet--"sv << std::endl
      << "controllerNumber ["sv << util::hex(packet->controllerNumber).to_string_view() << ']' << std::endl
      << "batteryState ["sv << util::hex(packet->batteryState).to_string_view() << ']' << std::endl
      << "batteryPercentage ["sv << util::hex(packet->batteryPercentage).to_string_view() << ']' << std::endl
      << "--end controller battery packet--"sv;
  }

  void
  print(void *payload) {
    auto header = (PNV_INPUT_HEADER) payload;

    switch (util::endian::little(header->magic)) {
      case MOUSE_MOVE_REL_MAGIC_GEN5:
        print((PNV_REL_MOUSE_MOVE_PACKET) payload);
        break;
      case MOUSE_MOVE_ABS_MAGIC:
        print((PNV_ABS_MOUSE_MOVE_PACKET) payload);
        break;
      case MOUSE_BUTTON_DOWN_EVENT_MAGIC_GEN5:
      case MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5:
        print((PNV_MOUSE_BUTTON_PACKET) payload);
        break;
      case SCROLL_MAGIC_GEN5:
        print((PNV_SCROLL_PACKET) payload);
        break;
      case SS_HSCROLL_MAGIC:
        print((PSS_HSCROLL_PACKET) payload);
        break;
      case KEY_DOWN_EVENT_MAGIC:
      case KEY_UP_EVENT_MAGIC:
        print((PNV_KEYBOARD_PACKET) payload);
        break;
      case UTF8_TEXT_EVENT_MAGIC:
        print((PNV_UNICODE_PACKET) payload);
        break;
      case MULTI_CONTROLLER_MAGIC_GEN5:
        print((PNV_MULTI_CONTROLLER_PACKET) payload);
        break;
      case SS_TOUCH_MAGIC:
        print((PSS_TOUCH_PACKET) payload);
        break;
      case SS_TOUCHPAD_MAGIC:
        print((PSS_TOUCHPAD_PACKET) payload);
        break;
      case SS_TOUCHPAD_FRAME_MAGIC:
        print((PSS_TOUCHPAD_FRAME_PACKET) payload);
        break;
      case SS_PEN_MAGIC:
        print((PSS_PEN_PACKET) payload);
        break;
      case pen_wire::magic:
        print(&reinterpret_cast<pen_wire::packet_t *>(payload)->pen);
        BOOST_LOG(debug) << "barrelRoll: " << pen_wire::decode_roll(reinterpret_cast<pen_wire::packet_t *>(payload)->barrelRoll);
        break;
      case SS_CONTROLLER_ARRIVAL_MAGIC:
        print((PSS_CONTROLLER_ARRIVAL_PACKET) payload);
        break;
      case SS_CONTROLLER_TOUCH_MAGIC:
        print((PSS_CONTROLLER_TOUCH_PACKET) payload);
        break;
      case SS_CONTROLLER_MOTION_MAGIC:
        print((PSS_CONTROLLER_MOTION_PACKET) payload);
        break;
      case SS_CONTROLLER_BATTERY_MAGIC:
        print((PSS_CONTROLLER_BATTERY_PACKET) payload);
        break;
    }
  }

  void
  passthrough(std::shared_ptr<input_t> &input, PNV_REL_MOUSE_MOVE_PACKET packet) {
    if (!config::input.mouse) {
      return;
    }

    input->mouse_left_button_timeout = DISABLE_LEFT_BUTTON_DELAY;
    platf::move_mouse(platf_input, util::endian::big(packet->deltaX), util::endian::big(packet->deltaY));
  }

  /**
   * @brief Converts client coordinates on the specified surface into screen coordinates.
   * @param input The input context.
   * @param val The cartesian coordinate pair to convert.
   * @param size The size of the client's surface containing the value.
   * @return The host-relative coordinate pair if a touchport is available.
   */
  std::optional<std::pair<float, float>>
  client_to_touchport(std::shared_ptr<input_t> &input, const std::pair<float, float> &val, const std::pair<float, float> &size) {
    auto &touch_port_event = input->touch_port_event;
    auto &touch_port = input->touch_port;
    if (touch_port_event->peek()) {
      touch_port = *touch_port_event->pop();
    }
    if (!touch_port) {
      BOOST_LOG(verbose) << "Ignoring early absolute input without a touch port"sv;
      return std::nullopt;
    }

    auto scalarX = touch_port.width / size.first;
    auto scalarY = touch_port.height / size.second;

    float x = std::clamp(val.first, 0.0f, size.first) * scalarX;
    float y = std::clamp(val.second, 0.0f, size.second) * scalarY;

    auto offsetX = touch_port.client_offsetX;
    auto offsetY = touch_port.client_offsetY;

    x = std::clamp(x, offsetX, (size.first * scalarX) - offsetX);
    y = std::clamp(y, offsetY, (size.second * scalarY) - offsetY);

    return std::pair { (x - offsetX) * touch_port.scalar_inv, (y - offsetY) * touch_port.scalar_inv };
  }

  /**
   * @brief Multiply a polar coordinate pair by a cartesian scaling factor.
   * @param r The radial coordinate.
   * @param angle The angular coordinate (radians).
   * @param scalar The scalar cartesian coordinate pair.
   * @return The scaled radial coordinate.
   */
  float
  multiply_polar_by_cartesian_scalar(float r, float angle, const std::pair<float, float> &scalar) {
    // Convert polar to cartesian coordinates
    float x = r * std::cos(angle);
    float y = r * std::sin(angle);

    // Scale the values
    x *= scalar.first;
    y *= scalar.second;

    // Convert the result back to a polar radial coordinate
    return std::sqrt(std::pow(x, 2) + std::pow(y, 2));
  }

  std::pair<float, float>
  scale_client_contact_area(const std::pair<float, float> &val, uint16_t rotation, const std::pair<float, float> &scalar) {
    // If the rotation is unknown, we'll just scale both axes equally by using
    // a 45-degree angle for our scaling calculations
    float angle = rotation == LI_ROT_UNKNOWN ? (M_PI / 4) : (rotation * (M_PI / 180));

    // If we have a major but not a minor axis, treat the touch as circular
    float major = val.first;
    float minor = val.second != 0.0f ? val.second : val.first;

    // The minor axis is perpendicular to major axis so the angle must be rotated by 90 degrees
    return { multiply_polar_by_cartesian_scalar(major, angle, scalar), multiply_polar_by_cartesian_scalar(minor, angle + (M_PI / 2), scalar) };
  }

  void
  passthrough(std::shared_ptr<input_t> &input, PNV_ABS_MOUSE_MOVE_PACKET packet) {
    if (!config::input.mouse) {
      return;
    }

    if (input->mouse_left_button_timeout == DISABLE_LEFT_BUTTON_DELAY) {
      input->mouse_left_button_timeout = ENABLE_LEFT_BUTTON_DELAY;
    }

    float x = util::endian::big(packet->x);
    float y = util::endian::big(packet->y);

    // Prevent divide by zero
    // Don't expect it to happen, but just in case
    if (!packet->width || !packet->height) {
      BOOST_LOG(warning) << "Moonlight passed invalid dimensions"sv;

      return;
    }

    auto width = (float) util::endian::big(packet->width);
    auto height = (float) util::endian::big(packet->height);

    auto tpcoords = client_to_touchport(input, { x, y }, { width, height });
    if (!tpcoords) {
      return;
    }

    auto &touch_port = input->touch_port;
    platf::touch_port_t abs_port {
      touch_port.offset_x, touch_port.offset_y,
      touch_port.env_width, touch_port.env_height
    };

    platf::abs_mouse(platf_input, abs_port, tpcoords->first, tpcoords->second);
  }

  static void
  emit_mouse_button(int button, bool release) {
#ifdef SUNSHINE_TESTS
    if (mouse_button_sink) {
      mouse_button_sink(button, release);
      return;
    }
#endif
    platf::button_mouse(platf_input, button, release);
  }

  void
  passthrough(std::shared_ptr<input_t> &input, PNV_MOUSE_BUTTON_PACKET packet) {
    if (!config::input.mouse) {
      return;
    }

    auto release = util::endian::little(packet->header.magic) == MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5;
    auto button = util::endian::big(packet->button);
    if (button > 0 && button < mouse_press.size()) {
      if (mouse_press[button] != release) {
        // button state is already what we want
        return;
      }

      mouse_press[button] = !release;
    }

    if (button == BUTTON_LEFT) {
      if (input->touch_port_event->peek()) {
        input->touch_port = *input->touch_port_event->pop();
      }
      const auto point = platf::get_mouse_loc(platf_input);
      BOOST_LOG(debug) << "Remote text context mouse input: release=" << release
                       << ", x=" << point.x << ", y=" << point.y
                       << ", has_viewport=" << static_cast<bool>(input->touch_port);
      if (input->touch_port) {
        auto &text_bridge = text_context::bridge_t::instance();
        if (text_bridge.input_tracking_active()) {
          text_bridge.record_mouse_button(
            input->session_id, release, point.x, point.y,
            input->touch_port.display_global_offset_x, input->touch_port.display_global_offset_y,
            input->touch_port.display_width, input->touch_port.display_height);
        }
      }
    }
    else if (button == BUTTON_RIGHT && !release) {
      // A remote right-click cancels a pending left-button candidate so a
      // press-drag-release sequence can't be mistaken for a text activation.
      text_context::bridge_t::instance().cancel_mouse(input->session_id);
    }
    /**
     * When Moonlight sends mouse input through absolute coordinates,
     * it's possible that BUTTON_RIGHT is pressed down immediately after releasing BUTTON_LEFT.
     * As a result, Sunshine will left-click on hyperlinks in the browser before right-clicking
     *
     * This can be solved by delaying BUTTON_LEFT, however, any delay on input is undesirable during gaming
     * As a compromise, Sunshine will only put delays on BUTTON_LEFT when
     * absolute mouse coordinates have been sent.
     *
     * Try to make sure BUTTON_RIGHT gets called before BUTTON_LEFT is released.
     *
     * input->mouse_left_button_timeout can only be nullptr
     * when the last mouse coordinates were absolute
     */
    if (button == BUTTON_LEFT && release && !input->mouse_left_button_timeout) {
      auto f = [=]() {
        auto left_released = mouse_press[BUTTON_LEFT];
        if (left_released) {
          // Already released left button
          return;
        }
        emit_mouse_button(BUTTON_LEFT, release);

        mouse_press[BUTTON_LEFT] = false;
        input->mouse_left_button_timeout = nullptr;
      };

      input->mouse_left_button_timeout = task_pool.pushDelayed(std::move(f), 10ms).task_id;

      return;
    }
    if (
      button == BUTTON_RIGHT && !release &&
      input->mouse_left_button_timeout > DISABLE_LEFT_BUTTON_DELAY) {
      emit_mouse_button(BUTTON_RIGHT, false);
      emit_mouse_button(BUTTON_RIGHT, true);

      mouse_press[BUTTON_RIGHT] = false;

      return;
    }

    emit_mouse_button(button, release);
  }

  short
  map_keycode(short keycode) {
    auto it = config::input.keybindings.find(keycode);
    if (it != std::end(config::input.keybindings)) {
      return it->second;
    }

    return keycode;
  }

  void
  update_modifier_state(input_t &input, uint16_t key_code, bool release) {
    const bool pressed = !release;
    switch (key_code) {
      case VKEY_SHIFT:
        input.shift_keys.generic_pressed = pressed;
        break;
      case VKEY_LSHIFT:
        input.shift_keys.left_pressed = pressed;
        break;
      case VKEY_RSHIFT:
        input.shift_keys.right_pressed = pressed;
        break;
      case VKEY_CONTROL:
        input.control_keys.generic_pressed = pressed;
        break;
      case VKEY_LCONTROL:
        input.control_keys.left_pressed = pressed;
        break;
      case VKEY_RCONTROL:
        input.control_keys.right_pressed = pressed;
        break;
      case VKEY_MENU:
        input.alt_keys.generic_pressed = pressed;
        break;
      case VKEY_LMENU:
        input.alt_keys.left_pressed = pressed;
        break;
      case VKEY_RMENU:
        input.alt_keys.right_pressed = pressed;
        break;
      default:
        break;
    }
  }

  /**
   * @brief Update flags for keyboard shortcut combo's
   */
  inline void
  update_shortcutFlags(input_t &input, uint16_t keyCode, bool release) {
    int *flags = &input.shortcutFlags;
    switch (keyCode) {
      case VKEY_SHIFT:
      case VKEY_LSHIFT:
      case VKEY_RSHIFT:
        if (release) {
          if (!input.shift_keys.any_pressed()) {
            *flags &= ~input_t::SHIFT;
          }
        }
        else {
          *flags |= input_t::SHIFT;
        }
        break;
      case VKEY_CONTROL:
      case VKEY_LCONTROL:
      case VKEY_RCONTROL:
        if (release) {
          if (!input.control_keys.any_pressed()) {
            *flags &= ~input_t::CTRL;
          }
        }
        else {
          *flags |= input_t::CTRL;
        }
        break;
      case VKEY_MENU:
      case VKEY_LMENU:
      case VKEY_RMENU:
        if (release) {
          if (!input.alt_keys.any_pressed()) {
            *flags &= ~input_t::ALT;
          }
        }
        else {
          *flags |= input_t::ALT;
        }
        break;
    }
  }

  bool
  is_modifier(uint16_t keyCode) {
    switch (keyCode) {
      case VKEY_SHIFT:
      case VKEY_LSHIFT:
      case VKEY_RSHIFT:
      case VKEY_CONTROL:
      case VKEY_LCONTROL:
      case VKEY_RCONTROL:
      case VKEY_MENU:
      case VKEY_LMENU:
      case VKEY_RMENU:
        return true;
      default:
        return false;
    }
  }

  void
  emit_keyboard_update(uint16_t key_code, bool release, uint8_t flags) {
#ifdef SUNSHINE_TESTS
    if (keyboard_sink()) {
      keyboard_sink()(testing::keyboard_event_t { key_code, release, flags });
      return;
    }
#endif
    platf::keyboard_update(platf_input, key_code, release, flags);
  }

  void
  send_key_and_modifiers(uint16_t key_code, bool release, uint8_t flags, uint8_t synthetic_modifiers) {
    if (!release) {
      // Press any synthetic modifiers required for this key
      if (synthetic_modifiers & MODIFIER_SHIFT) {
        emit_keyboard_update(VKEY_SHIFT, false, flags);
      }
      if (synthetic_modifiers & MODIFIER_CTRL) {
        emit_keyboard_update(VKEY_CONTROL, false, flags);
      }
      if (synthetic_modifiers & MODIFIER_ALT) {
        emit_keyboard_update(VKEY_MENU, false, flags);
      }
    }

    emit_keyboard_update(map_keycode(key_code), release, flags);

    if (!release) {
      // Raise any synthetic modifier keys we pressed
      if (synthetic_modifiers & MODIFIER_SHIFT) {
        emit_keyboard_update(VKEY_SHIFT, true, flags);
      }
      if (synthetic_modifiers & MODIFIER_CTRL) {
        emit_keyboard_update(VKEY_CONTROL, true, flags);
      }
      if (synthetic_modifiers & MODIFIER_ALT) {
        emit_keyboard_update(VKEY_MENU, true, flags);
      }
    }
  }

  void
  repeat_key(uint16_t key_code, uint8_t flags, uint8_t synthetic_modifiers) {
    // If key no longer pressed, stop repeating
    if (!key_press[make_kpid(key_code, flags)]) {
      key_press_repeat_id = nullptr;
      return;
    }

    send_key_and_modifiers(key_code, false, flags, synthetic_modifiers);

    key_press_repeat_id = task_pool.pushDelayed(repeat_key, config::input.key_repeat_period, key_code, flags, synthetic_modifiers).task_id;
  }

  void
  passthrough(std::shared_ptr<input_t> &input, PNV_KEYBOARD_PACKET packet) {
    if (!config::input.keyboard) {
      return;
    }

    auto release = util::endian::little(packet->header.magic) == KEY_UP_EVENT_MAGIC;
    auto keyCode = packet->keyCode & 0x00FF;

    update_modifier_state(*input, keyCode, release);

    // Right Alt is optionally remapped to Left Win by the configuration UI. In that mode,
    // the client Alt bit describes the remapped key and must not trigger a synthetic Alt.
    int modifiers = packet->modifiers;
    if (map_keycode(VKEY_RMENU) == VKEY_LWIN &&
        input->alt_keys.right_pressed && !input->alt_keys.left_pressed) {
      modifiers &= ~MODIFIER_ALT;
    }

    // Set synthetic modifier flags if the keyboard packet is requesting modifier
    // keys that are not current pressed.
    uint8_t synthetic_modifiers = 0;
    if (!release && !is_modifier(keyCode)) {
      if (!(input->shortcutFlags & input_t::SHIFT) && (modifiers & MODIFIER_SHIFT)) {
        synthetic_modifiers |= MODIFIER_SHIFT;
      }
      if (!(input->shortcutFlags & input_t::CTRL) && (modifiers & MODIFIER_CTRL)) {
        synthetic_modifiers |= MODIFIER_CTRL;
      }
      if (!(input->shortcutFlags & input_t::ALT) && (modifiers & MODIFIER_ALT)) {
        synthetic_modifiers |= MODIFIER_ALT;
      }
    }

    auto &pressed = key_press[make_kpid(keyCode, packet->flags)];
    if (!pressed) {
      if (!release) {
        // A new key has been pressed down, we need to check for key combo's
        // If a key-combo has been pressed down, don't pass it through
        if (input->shortcutFlags == input_t::SHORTCUT && apply_shortcut(keyCode) > 0) {
          return;
        }

        if (key_press_repeat_id) {
          task_pool.cancel(key_press_repeat_id);
        }

        if (config::input.key_repeat_delay.count() > 0) {
          key_press_repeat_id = task_pool.pushDelayed(repeat_key, config::input.key_repeat_delay, keyCode, packet->flags, synthetic_modifiers).task_id;
        }
      }
      else {
        // Already released
        return;
      }
    }
    else if (!release) {
      // Already pressed down key
      return;
    }

    pressed = !release;

    send_key_and_modifiers(keyCode, release, packet->flags, synthetic_modifiers);

    update_shortcutFlags(*input, keyCode, release);
  }

  /**
   * @brief Called to pass a vertical scroll message the platform backend.
   * @param input The input context pointer.
   * @param packet The scroll packet.
   */
  void
  passthrough(std::shared_ptr<input_t> &input, PNV_SCROLL_PACKET packet) {
    if (!config::input.mouse) {
      return;
    }

    // Scrolling invalidates any pending left-button click candidate.
    text_context::bridge_t::instance().cancel_mouse(input->session_id);

    if (config::input.high_resolution_scrolling) {
      platf::scroll(platf_input, util::endian::big(packet->scrollAmt1));
    }
    else {
      input->accumulated_vscroll_delta += util::endian::big(packet->scrollAmt1);
      auto full_ticks = input->accumulated_vscroll_delta / WHEEL_DELTA;
      if (full_ticks) {
        // Send any full ticks that have accumulated and store the rest
        platf::scroll(platf_input, full_ticks * WHEEL_DELTA);
        input->accumulated_vscroll_delta -= full_ticks * WHEEL_DELTA;
      }
    }
  }

  /**
   * @brief Called to pass a horizontal scroll message the platform backend.
   * @param input The input context pointer.
   * @param packet The scroll packet.
   */
  void
  passthrough(std::shared_ptr<input_t> &input, PSS_HSCROLL_PACKET packet) {
    if (!config::input.mouse) {
      return;
    }

    // Scrolling invalidates any pending left-button click candidate.
    text_context::bridge_t::instance().cancel_mouse(input->session_id);

    if (config::input.high_resolution_scrolling) {
      platf::hscroll(platf_input, util::endian::big(packet->scrollAmount));
    }
    else {
      input->accumulated_hscroll_delta += util::endian::big(packet->scrollAmount);
      auto full_ticks = input->accumulated_hscroll_delta / WHEEL_DELTA;
      if (full_ticks) {
        // Send any full ticks that have accumulated and store the rest
        platf::hscroll(platf_input, full_ticks * WHEEL_DELTA);
        input->accumulated_hscroll_delta -= full_ticks * WHEEL_DELTA;
      }
    }
  }

  void
  passthrough(PNV_UNICODE_PACKET packet) {
    if (!config::input.keyboard) {
      return;
    }

    auto size = util::endian::big(packet->header.size) - sizeof(packet->header.magic);
    platf::unicode(platf_input, packet->text, size);
  }

  /**
   * @brief Called to pass a controller arrival message to the platform backend.
   * @param input The input context pointer.
   * @param packet The controller arrival packet.
   */
  void
  passthrough(std::shared_ptr<input_t> &input, PSS_CONTROLLER_ARRIVAL_PACKET packet) {
    if (!config::input.controller) {
      return;
    }

    if (packet->controllerNumber < 0 || packet->controllerNumber >= input->gamepads.size()) {
      BOOST_LOG(warning) << "ControllerNumber out of range ["sv << packet->controllerNumber << ']';
      return;
    }

    const int number = packet->controllerNumber;
    auto &slot = input->gamepads[number];
    const ds5::arrival::meta_t incoming { packet->type, util::endian::little(packet->capabilities),
                                          util::endian::little(packet->supportedButtonFlags) };
    const auto action = ds5::arrival::decide(slot.id >= 0, slot.from_arrival, slot.arrival_meta, incoming);
    {
      /* Every allocation decision is logged; a pad announced again is logged once, then once in five seconds. */
      const auto now = std::chrono::steady_clock::now();
      const bool repeat = action == ds5::arrival::action_e::ignore_duplicate || action == ds5::arrival::action_e::ignore_conflict;
      auto &last = input->last_arrival_log[number];
      if (!repeat || last == std::chrono::steady_clock::time_point {} || now - last >= CONTROLLER_WARNING_INTERVAL) {
        BOOST_LOG(info) << "Controller arrival: controllerNumber="sv << number << " type="sv << static_cast<int>(incoming.type)
                        << " capabilities="sv << incoming.capabilities << " supportedButtons=0x"sv << std::hex << incoming.supported_buttons
                        << std::dec << " slot="sv << (slot.id < 0 ? "free"sv : slot.from_arrival ? "pad from arrival"sv : "pad from multi-controller packet"sv)
                        << " -> "sv << ds5::arrival::to_string(action)
                        << (input->arrival_suppressed[number] != 0 ? " (" + std::to_string(input->arrival_suppressed[number]) + " repeats held back)" : std::string {});
        last = now;
        input->arrival_suppressed[number] = 0;
      }
      else {
        ++input->arrival_suppressed[number];
      }
    }
    if (action == ds5::arrival::action_e::ignore_duplicate || action == ds5::arrival::action_e::ignore_conflict) {
      return;
    }
    if (action == ds5::arrival::action_e::replace) {
      slot.reset_state();
      free_gamepad(platf_input, slot.id);
      slot.ds5.store(false, std::memory_order_relaxed);
      slot.id = -1;
      slot.from_arrival = false;
      set_pad_facts(*input, number, {});
      input->touchpad_pointer[number].reset();
      input->precision_touchpad_button[number] = false;
      input->precision_touchpad_active[number] = false;
      input->precision_touchpad_pointer[number] = 0;
    }

    platf::gamepad_arrival_t arrival {
      packet->type,
      util::endian::little(packet->capabilities),
      util::endian::little(packet->supportedButtonFlags),
    };

    auto id = alloc_id(gamepadMask);
    if (id < 0) {
      return;
    }

    // Allocate a new gamepad
    input->gamepads[packet->controllerNumber].reset_state();
    if (platf::alloc_gamepad(
          platf_input, { id, packet->controllerNumber }, arrival, input->feedback_queue, input->client_gamepad)) {
      free_id(gamepadMask, id);
      return;
    }

    slot.from_arrival = true;
    slot.arrival_meta = incoming;
    input->gamepads[packet->controllerNumber].ds5.store(
      platf::gamepad_is_ds5(platf_input, id), std::memory_order_relaxed);
    set_pad_facts(*input, number, platf::gamepad_selection::pad_facts_t {
                                  .allocated = true,
                                  .playstation_arrival = arrival.type == platf::gamepad_selection::playstation_arrival_type,
                                  .dualsense_identity = platf::gamepad_selection::identifies_dualsense(arrival.type, arrival.capabilities),
                                  .virtual_type = platf::gamepad_virtual_type(platf_input, id),
                                });
    input->gamepads[packet->controllerNumber].id = id;
    apply_cached_ds5_status(*input, packet->controllerNumber);
  }

  /**
   * @brief Called to pass a touch message to the platform backend.
   * @param input The input context pointer.
   * @param packet The touch packet.
   */
  void
  passthrough(std::shared_ptr<input_t> &input, PSS_TOUCH_PACKET packet) {
    if (!config::input.mouse) {
      return;
    }

    // Convert the client normalized coordinates to touchport coordinates
    auto coords = client_to_touchport(input,
      { from_clamped_netfloat(packet->x, 0.0f, 1.0f) * 65535.f,
        from_clamped_netfloat(packet->y, 0.0f, 1.0f) * 65535.f },
      { 65535.f, 65535.f });
    if (!coords) {
      return;
    }

    auto &touch_port = input->touch_port;
    platf::touch_port_t abs_port {
      touch_port.offset_x, touch_port.offset_y,
      touch_port.env_width, touch_port.env_height
    };

    // Renormalize the coordinates
    coords->first /= abs_port.width;
    coords->second /= abs_port.height;

    // Normalize rotation value to 0-359 degree range
    auto rotation = util::endian::little(packet->rotation);
    if (rotation != LI_ROT_UNKNOWN) {
      rotation %= 360;
    }

    // Normalize the contact area based on the touchport
    auto contact_area = scale_client_contact_area(
      { from_clamped_netfloat(packet->contactAreaMajor, 0.0f, 1.0f) * 65535.f,
        from_clamped_netfloat(packet->contactAreaMinor, 0.0f, 1.0f) * 65535.f },
      rotation,
      { abs_port.width / 65535.f, abs_port.height / 65535.f });

    platf::touch_input_t touch {
      packet->eventType,
      rotation,
      util::endian::little(packet->pointerId),
      coords->first,
      coords->second,
      from_clamped_netfloat(packet->pressureOrDistance, 0.0f, 1.0f),
      contact_area.first,
      contact_area.second,
    };

    auto &text_bridge = text_context::bridge_t::instance();
    if (text_bridge.input_tracking_active()) {
      const auto screen_x = touch_port.display_global_offset_x +
                            static_cast<std::int32_t>(std::lround(touch.x * abs_port.width));
      const auto screen_y = touch_port.display_global_offset_y +
                            static_cast<std::int32_t>(std::lround(touch.y * abs_port.height));
      if (touch.eventType != LI_TOUCH_EVENT_MOVE && touch.eventType != LI_TOUCH_EVENT_HOVER &&
          touch.eventType != LI_TOUCH_EVENT_HOVER_LEAVE) {
        BOOST_LOG(debug) << "Remote text context touch input: type=" << static_cast<int>(touch.eventType)
                         << ", x=" << screen_x << ", y=" << screen_y
                         << ", viewport=" << touch_port.display_width << 'x' << touch_port.display_height;
      }
      // Capture geometry is the selected display's size, not the whole virtual
      // desktop: UIA/caret rectangles are reported desktop-global and the bridge
      // subtracts this port's offset before the client divides by these extents.
      text_bridge.record_touch(
        input->session_id, touch.eventType, touch.pointerId, screen_x, screen_y,
        touch_port.display_global_offset_x, touch_port.display_global_offset_y,
        static_cast<std::uint32_t>(touch_port.display_width), static_cast<std::uint32_t>(touch_port.display_height));
    }

#ifdef SUNSHINE_TESTS
    // Unit-test inputs do not allocate a platform client context. Do not pass a
    // null context into platform handlers that expect their concrete state.
    if (!input->client_context) {
      return;
    }
#endif
    platf::touch_update(input->client_context.get(), abs_port, touch);
  }

  /**
   * @brief Called to pass a touchpad message to the platform backend.
   * @param input The input context pointer.
   * @param packet The touchpad packet.
   */
  void
  passthrough(std::shared_ptr<input_t> &input, PSS_TOUCHPAD_PACKET packet) {
    if (!config::input.mouse) {
      return;
    }

    auto rotation = util::endian::little(packet->rotation);
    if (rotation != LI_ROT_UNKNOWN) {
      rotation %= 360;
    }

    platf::touchpad_input_t touchpad {
      packet->eventType,
      packet->buttonState,
      rotation,
      util::endian::little(packet->deviceWidthMm),
      util::endian::little(packet->deviceHeightMm),
      util::endian::little(packet->pointerId),
      from_clamped_netfloat(packet->x, 0.0f, 1.0f),
      from_clamped_netfloat(packet->y, 0.0f, 1.0f),
      from_clamped_netfloat(packet->pressure, 0.0f, 1.0f),
      from_clamped_netfloat(packet->contactAreaMajor, 0.0f, 1.0f),
      from_clamped_netfloat(packet->contactAreaMinor, 0.0f, 1.0f),
    };

#ifdef SUNSHINE_TESTS
    if (!input->client_context) {
      return;
    }
#endif
    platf::touchpad_update(input->client_context.get(), touchpad);
  }

  /**
   * @brief Called to pass a batched touchpad frame message to the platform backend.
   * @details Forwards a full hardware touchpad frame (all simultaneous contacts) to the
   *          platform backend. Frame passthrough is gated on native touchpad optimization
   *          so the toggle can fall back to per-contact updates for mixed/old clients.
   * @param input The input context pointer.
   * @param packet The touchpad frame packet.
   */
  void
  passthrough(std::shared_ptr<input_t> &input, PSS_TOUCHPAD_FRAME_PACKET packet) {
    if (!config::input.mouse || !config::input.native_touchpad_optimization) {
      return;
    }

    // The platform-side contact array (platf::MAX_TOUCHPAD_FRAME_CONTACTS) must hold at
    // least as many contacts as the wire protocol can carry, otherwise the copy loop
    // below would write out of bounds.
    static_assert(platf::MAX_TOUCHPAD_FRAME_CONTACTS >= SS_TOUCHPAD_FRAME_MAX_CONTACTS,
      "platform touchpad frame capacity must cover the protocol maximum");

    auto rotation = util::endian::little(packet->rotation);
    if (rotation != LI_ROT_UNKNOWN) {
      rotation %= 360;
    }

    auto contact_count = packet->contactCount;
    if (contact_count > SS_TOUCHPAD_FRAME_MAX_CONTACTS) {
      BOOST_LOG(warning) << "Touchpad frame contact count out of range ["sv << (uint32_t) contact_count << ']';
      contact_count = SS_TOUCHPAD_FRAME_MAX_CONTACTS;
    }

    platf::touchpad_frame_t touchpad {};
    touchpad.contactCount = contact_count;
    touchpad.buttonState = packet->buttonState;
    touchpad.rotation = rotation;
    touchpad.deviceWidthMm = util::endian::little(packet->deviceWidthMm);
    touchpad.deviceHeightMm = util::endian::little(packet->deviceHeightMm);

    for (std::uint8_t i = 0; i < contact_count; i++) {
      touchpad.contacts[i] = {
        packet->contacts[i].eventType,
        util::endian::little(packet->contacts[i].pointerId),
        from_touchpad_frame_uint16(packet->contacts[i].x),
        from_touchpad_frame_uint16(packet->contacts[i].y),
        from_touchpad_frame_uint16(packet->contacts[i].pressure),
      };
    }

#ifdef SUNSHINE_TESTS
    if (!input->client_context) {
      return;
    }
#endif
    platf::touchpad_frame_update(input->client_context.get(), touchpad);
  }

  /**
   * @brief Called to pass a pen message to the platform backend.
   * @param input The input context pointer.
   * @param packet The pen packet.
   */
  void
  passthrough(std::shared_ptr<input_t> &input, PSS_PEN_PACKET packet, std::uint16_t barrel_roll = pen_wire::unknown) {
    if (!config::input.mouse) {
      return;
    }

    // Convert the client normalized coordinates to touchport coordinates
    auto coords = client_to_touchport(input,
      { from_clamped_netfloat(packet->x, 0.0f, 1.0f) * 65535.f,
        from_clamped_netfloat(packet->y, 0.0f, 1.0f) * 65535.f },
      { 65535.f, 65535.f });
    if (!coords) {
      return;
    }

    auto &touch_port = input->touch_port;
    platf::touch_port_t abs_port {
      touch_port.offset_x, touch_port.offset_y,
      touch_port.env_width, touch_port.env_height
    };

    // Renormalize the coordinates
    coords->first /= abs_port.width;
    coords->second /= abs_port.height;

    // Normalize rotation value to 0-359 degree range
    auto rotation = util::endian::little(packet->rotation);
    if (rotation != LI_ROT_UNKNOWN) {
      rotation %= 360;
    }

    // Normalize the contact area based on the touchport
    auto contact_area = scale_client_contact_area(
      { from_clamped_netfloat(packet->contactAreaMajor, 0.0f, 1.0f) * 65535.f,
        from_clamped_netfloat(packet->contactAreaMinor, 0.0f, 1.0f) * 65535.f },
      rotation,
      { abs_port.width / 65535.f, abs_port.height / 65535.f });

    platf::pen_input_t pen {
      packet->eventType,
      packet->toolType,
      packet->penButtons,
      packet->tilt,
      rotation,
      coords->first,
      coords->second,
      from_clamped_netfloat(packet->pressureOrDistance, 0.0f, 1.0f),
      contact_area.first,
      contact_area.second,
      barrel_roll == pen_wire::unknown ? rotation : barrel_roll,
    };

#ifdef SUNSHINE_TESTS
    if (!input->client_context) {
      return;
    }
#endif
    platf::pen_update(input->client_context.get(), abs_port, pen);
  }

  /**
   * @brief Maps a controller touch event to a host-pointer phase.
   */
  ds5::tuning::runtime::TouchPhase
  touch_pointer_phase(std::uint8_t event_type) {
    using ds5::tuning::runtime::TouchPhase;
    if (event_type == LI_TOUCH_EVENT_DOWN) return TouchPhase::down;
    if (event_type == LI_TOUCH_EVENT_UP) return TouchPhase::up;
    if (event_type == LI_TOUCH_EVENT_CANCEL_ALL) return TouchPhase::cancel;
    return TouchPhase::move;
  }

  /**
   * @brief Called to pass a controller touch message to the platform backend.
   * @param input The input context pointer.
   * @param packet The controller touch packet.
   */
  void
  passthrough(std::shared_ptr<input_t> &input, PSS_CONTROLLER_TOUCH_PACKET packet) {
    if (!config::input.controller) {
      return;
    }

    if (packet->controllerNumber < 0 || packet->controllerNumber >= input->gamepads.size()) {
      BOOST_LOG(warning) << "ControllerNumber out of range ["sv << packet->controllerNumber << ']';
      return;
    }

    auto &gamepad = input->gamepads[packet->controllerNumber];
    if (gamepad.id < 0) {
      log_unallocated_controller(*input, packet->controllerNumber);
      return;
    }

    platf::gamepad_touch_t touch {
      { gamepad.id, packet->controllerNumber },
      packet->eventType,
      util::endian::little(packet->pointerId),
      from_clamped_netfloat(packet->x, 0.0f, 1.0f),
      from_clamped_netfloat(packet->y, 0.0f, 1.0f),
      from_clamped_netfloat(packet->pressure, 0.0f, 1.0f),
    };

    // Design section 16.4.7: controller keeps the contact in the virtual pad,
    // hostPointer turns it into relative motion, precision feeds the platform
    // synthetic touchpad.  The pointer math itself is in touchpad_mapper.h.
    // Windows sources: ds5-ms-sendinput-20261031 for the pointer stream,
    // ds5-ms-createsyntheticpointerdevice2-20261031 and
    // ds5-ms-injectsyntheticpointerinput-20261031 for the touchpad.
    auto control = ds5::tuning::runtime::touchpad_control();
    if (control.output == ds5::tuning::runtime::TouchpadOutput::off) return;
    if (control.output != ds5::tuning::runtime::TouchpadOutput::controller &&
        touch.eventType != LI_TOUCH_EVENT_DOWN && touch.eventType != LI_TOUCH_EVENT_MOVE &&
        touch.eventType != LI_TOUCH_EVENT_UP && touch.eventType != LI_TOUCH_EVENT_CANCEL_ALL) {
      return;
    }

    if (control.output == ds5::tuning::runtime::TouchpadOutput::precision) {
      // Precision touch is optional: a host without the synthetic touchpad
      // capability keeps the contact on the virtual controller instead of
      // dropping it.  Cache the probe, since the platform query is not part of
      // the report hot path.
      static const bool touchpad_supported = (platf::get_capabilities({}) & platf::platform_caps::touchpad) != 0;
      if (!touchpad_supported || !input->client_context) {
        platf::gamepad_touch(platf_input, touch);
        return;
      }
      platf::touchpad_input_t touchpad {
        touch.eventType,
        static_cast<std::uint8_t>(input->precision_touchpad_button[packet->controllerNumber] ? 0x01 : 0x00),
        LI_ROT_UNKNOWN,
        0,
        0,
        touch.pointerId,
        touch.x,
        touch.y,
        touch.pressure,
        0.0f,
        0.0f,
      };
      input->precision_touchpad_active[packet->controllerNumber] =
        touch.eventType == LI_TOUCH_EVENT_DOWN || touch.eventType == LI_TOUCH_EVENT_MOVE;
      input->precision_touchpad_pointer[packet->controllerNumber] = touch.pointerId;
      input->precision_touchpad_x[packet->controllerNumber] = touch.x;
      input->precision_touchpad_y[packet->controllerNumber] = touch.y;
      platf::touchpad_update(input->client_context.get(), touchpad);
      return;
    }

    if (control.output == ds5::tuning::runtime::TouchpadOutput::host_pointer) {
      control.surface_width = input->touch_port.width > 0 ? input->touch_port.width : 1920;
      control.surface_height = input->touch_port.height > 0 ? input->touch_port.height : 1080;
      const auto event = input->touchpad_pointer[packet->controllerNumber].touch(
        touch_pointer_phase(touch.eventType), touch.pointerId, touch.x, touch.y, control);
      if (event.move_x != 0 || event.move_y != 0) {
        platf::move_mouse(platf_input, event.move_x, event.move_y);
      }
      if (event.scroll != 0) {
        platf::scroll(platf_input, event.scroll);
      }
      return;
    }

    platf::gamepad_touch(platf_input, touch);
  }

  /**
   * @brief Called to pass a controller motion message to the platform backend.
   * @param input The input context pointer.
   * @param packet The controller motion packet.
   */
  void
  passthrough(std::shared_ptr<input_t> &input, PSS_CONTROLLER_MOTION_PACKET packet) {
    if (!config::input.controller) {
      return;
    }

    if (packet->controllerNumber < 0 || packet->controllerNumber >= input->gamepads.size()) {
      BOOST_LOG(warning) << "ControllerNumber out of range ["sv << packet->controllerNumber << ']';
      return;
    }

    auto &gamepad = input->gamepads[packet->controllerNumber];
    if (gamepad.id < 0) {
      log_unallocated_controller(*input, packet->controllerNumber);
      return;
    }

    platf::gamepad_motion_t motion {
      { gamepad.id, packet->controllerNumber },
      packet->motionType,
      from_netfloat(packet->x),
      from_netfloat(packet->y),
      from_netfloat(packet->z),
    };

    platf::gamepad_motion(platf_input, motion);
  }

  /**
   * @brief Called to pass a controller battery message to the platform backend.
   * @param input The input context pointer.
   * @param packet The controller battery packet.
   */
  void
  passthrough(std::shared_ptr<input_t> &input, PSS_CONTROLLER_BATTERY_PACKET packet) {
    if (!config::input.controller) {
      return;
    }

    if (packet->controllerNumber < 0 || packet->controllerNumber >= input->gamepads.size()) {
      BOOST_LOG(warning) << "ControllerNumber out of range ["sv << packet->controllerNumber << ']';
      return;
    }

    auto &gamepad = input->gamepads[packet->controllerNumber];
    if (gamepad.id < 0) {
      log_unallocated_controller(*input, packet->controllerNumber);
      return;
    }

    platf::gamepad_battery_t battery {
      { gamepad.id, packet->controllerNumber },
      packet->batteryState,
      packet->batteryPercentage
    };

    platf::gamepad_battery(platf_input, battery);
  }

  void
  passthrough(std::shared_ptr<input_t> &input, PNV_MULTI_CONTROLLER_PACKET packet) {
    if (!config::input.controller) {
      return;
    }

    if (packet->controllerNumber < 0 || packet->controllerNumber >= input->gamepads.size()) {
      BOOST_LOG(warning) << "ControllerNumber out of range ["sv << packet->controllerNumber << ']';

      return;
    }

    auto &gamepad = input->gamepads[packet->controllerNumber];

    // If this is an event for a new gamepad, create the gamepad now. Ideally, the client would
    // send a controller arrival instead of this but it's still supported for legacy clients.
    if ((packet->activeGamepadMask & (1 << packet->controllerNumber)) && gamepad.id < 0) {
      auto id = alloc_id(gamepadMask);
      if (id < 0) {
        return;
      }

      gamepad.reset_state();
      BOOST_LOG(info) << "Controller created by a multi-controller packet (no arrival data): controllerNumber="sv << packet->controllerNumber
                      << " activeGamepadMask=0x"sv << std::hex << static_cast<unsigned>(static_cast<std::uint16_t>(packet->activeGamepadMask)) << std::dec
                      << " buttons=0x"sv << std::hex << static_cast<unsigned>(static_cast<std::uint16_t>(packet->buttonFlags)) << std::dec
                      << " sticks="sv << packet->leftStickX << ','  << packet->leftStickY << ' ' << packet->rightStickX << ',' << packet->rightStickY;
      if (platf::alloc_gamepad(
            platf_input, { id, (uint8_t) packet->controllerNumber }, {}, input->feedback_queue, input->client_gamepad)) {
        free_id(gamepadMask, id);
        return;
      }

      gamepad.ds5.store(platf::gamepad_is_ds5(platf_input, id), std::memory_order_relaxed);
      gamepad.id = id;
      gamepad.from_arrival = false;
      set_pad_facts(*input, packet->controllerNumber, platf::gamepad_selection::pad_facts_t {
                                                          .allocated = true,
                                                          .virtual_type = platf::gamepad_virtual_type(platf_input, id),
                                                        });
    }
    else if (!(packet->activeGamepadMask & (1 << packet->controllerNumber)) && gamepad.id >= 0) {
      // If this is the final event for a gamepad being removed, free the gamepad and return.
      gamepad.reset_state();
      free_gamepad(platf_input, gamepad.id);
      set_pad_facts(*input, packet->controllerNumber, {});
      gamepad.ds5.store(false, std::memory_order_relaxed);
      gamepad.id = -1;
      gamepad.from_arrival = false;
      input->touchpad_pointer[packet->controllerNumber].reset();
      input->precision_touchpad_button[packet->controllerNumber] = false;
      input->precision_touchpad_active[packet->controllerNumber] = false;
      input->precision_touchpad_pointer[packet->controllerNumber] = 0;
      return;
    }

    // If this gamepad has not been initialized, ignore it.
    // This could happen when platf::alloc_gamepad fails
    if (gamepad.id < 0) {
      log_unallocated_controller(*input, packet->controllerNumber);
      return;
    }

    std::uint16_t bf = packet->buttonFlags;
    std::uint32_t bf2 = packet->buttonFlags2;
    platf::gamepad_state_t gamepad_state {
      bf | (bf2 << 16),
      packet->leftTrigger,
      packet->rightTrigger,
      packet->leftStickX,
      packet->leftStickY,
      packet->rightStickX,
      packet->rightStickY
    };

    auto bf_new = gamepad_state.buttonFlags;
    gamepad.client_home_pressed = (bf_new & platf::HOME) != 0;
    switch (gamepad.back_button_state) {
      case button_state_e::UP:
        if (!(platf::BACK & bf_new)) {
          gamepad.back_button_state = button_state_e::NONE;
        }
        gamepad_state.buttonFlags &= ~platf::BACK;
        break;
      case button_state_e::DOWN:
        if (platf::BACK & bf_new) {
          gamepad.back_button_state = button_state_e::NONE;
        }
        gamepad_state.buttonFlags |= platf::BACK;
        break;
      case button_state_e::NONE:
        break;
    }

    if (gamepad.home_release_timeout_id) gamepad_state.buttonFlags |= platf::HOME;
    bf = gamepad_state.buttonFlags ^ gamepad.gamepad_state.buttonFlags;
    bf_new = gamepad_state.buttonFlags;

    if (platf::BACK & bf) {
      if (platf::BACK & bf_new) {
        // Don't emulate home button if timeout < 0
        if (config::input.back_button_timeout >= 0ms) {
          auto f = [input, controller = packet->controllerNumber, generation = gamepad.generation]() {
            auto &gamepad = input->gamepads[controller];
            if (gamepad.id < 0 || gamepad.generation != generation) return;
            gamepad.back_timeout_id = nullptr;
            task_pool.cancel(gamepad.home_release_timeout_id);
            const auto home_press_generation = ++gamepad.home_press_generation;

            auto &state = gamepad.gamepad_state;

            // Force the back button up
            gamepad.back_button_state = button_state_e::UP;
            state.buttonFlags &= ~platf::BACK;
            platf::gamepad_update(platf_input, gamepad.id, state);

            // Press Home button
            state.buttonFlags |= platf::HOME;
            platf::gamepad_update(platf_input, gamepad.id, state);

            // Keep the input worker responsive to removal during the Home press.
            // A delayed release from the old device must never modify a reused slot.
            auto release_home = [input, controller, generation, home_press_generation]() {
              auto &gamepad = input->gamepads[controller];
              if (gamepad.id < 0 || gamepad.generation != generation || gamepad.home_press_generation != home_press_generation) return;
              gamepad.home_release_timeout_id = nullptr;
              if (!gamepad.client_home_pressed) gamepad.gamepad_state.buttonFlags &= ~platf::HOME;
              platf::gamepad_update(platf_input, gamepad.id, gamepad.gamepad_state);
            };
            gamepad.home_release_timeout_id = task_pool.pushDelayed(std::move(release_home), std::chrono::milliseconds(100)).task_id;
          };

          gamepad.back_timeout_id = task_pool.pushDelayed(std::move(f), config::input.back_button_timeout).task_id;
        }
      }
      else if (gamepad.back_timeout_id) {
        task_pool.cancel(gamepad.back_timeout_id);
        gamepad.back_timeout_id = nullptr;
      }
    }

    const auto touchpad_control = ds5::tuning::runtime::touchpad_control();
    if (touchpad_control.output != ds5::tuning::runtime::TouchpadOutput::controller) {
      const bool touchpad_pressed = (gamepad_state.buttonFlags & platf::TOUCHPAD_BUTTON) != 0;
      if (touchpad_control.output == ds5::tuning::runtime::TouchpadOutput::host_pointer) {
        const auto event = input->touchpad_pointer[packet->controllerNumber].button(touchpad_pressed, touchpad_control);
        if (event.mouse_button != 0) {
          platf::button_mouse(platf_input, event.mouse_button, event.mouse_release);
        }
        if (event.consume) gamepad_state.buttonFlags &= ~platf::TOUCHPAD_BUTTON;
      }
      else {
        // Off and precision both take the click away from the virtual
        // controller; precision replays it through the touchpad contact.
        const bool previous = input->precision_touchpad_button[packet->controllerNumber];
        input->precision_touchpad_button[packet->controllerNumber] = touchpad_pressed;
        gamepad_state.buttonFlags &= ~platf::TOUCHPAD_BUTTON;
        if (touchpad_control.output == ds5::tuning::runtime::TouchpadOutput::precision &&
            previous != touchpad_pressed &&
            input->precision_touchpad_active[packet->controllerNumber] &&
            input->client_context) {
          platf::touchpad_input_t button_only {
            LI_TOUCH_EVENT_BUTTON_ONLY,
            static_cast<std::uint8_t>(touchpad_pressed ? 0x01 : 0x00),
            LI_ROT_UNKNOWN,
            0,
            0,
            input->precision_touchpad_pointer[packet->controllerNumber],
            input->precision_touchpad_x[packet->controllerNumber],
            input->precision_touchpad_y[packet->controllerNumber],
            0.0f,
            0.0f,
            0.0f,
          };
          platf::touchpad_update(input->client_context.get(), button_only);
        }
      }
    }

    platf::gamepad_update(platf_input, gamepad.id, gamepad_state);

    gamepad.gamepad_state = gamepad_state;
  }

  enum class batch_result_e {
    batched,  ///< This entry was batched with the source entry
    not_batchable,  ///< Not eligible to batch but continue attempts to batch
    terminate_batch,  ///< Stop trying to batch with this entry
  };

  /**
   * @brief Batch two relative mouse messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e
  batch(PNV_REL_MOUSE_MOVE_PACKET dest, PNV_REL_MOUSE_MOVE_PACKET src) {
    short deltaX, deltaY;

    // Batching is safe as long as the result doesn't overflow a 16-bit integer
    if (__builtin_add_overflow(util::endian::big(dest->deltaX), util::endian::big(src->deltaX), &deltaX)) {
      return batch_result_e::terminate_batch;
    }
    if (__builtin_add_overflow(util::endian::big(dest->deltaY), util::endian::big(src->deltaY), &deltaY)) {
      return batch_result_e::terminate_batch;
    }

    // Take the sum of deltas
    dest->deltaX = util::endian::big(deltaX);
    dest->deltaY = util::endian::big(deltaY);
    return batch_result_e::batched;
  }

  /**
   * @brief Batch two absolute mouse messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e
  batch(PNV_ABS_MOUSE_MOVE_PACKET dest, PNV_ABS_MOUSE_MOVE_PACKET src) {
    // Batching must only happen if the reference width and height don't change
    if (dest->width != src->width || dest->height != src->height) {
      return batch_result_e::terminate_batch;
    }

    // Take the latest absolute position
    *dest = *src;
    return batch_result_e::batched;
  }

  /**
   * @brief Batch two vertical scroll messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e
  batch(PNV_SCROLL_PACKET dest, PNV_SCROLL_PACKET src) {
    short scrollAmt;

    // Batching is safe as long as the result doesn't overflow a 16-bit integer
    if (__builtin_add_overflow(util::endian::big(dest->scrollAmt1), util::endian::big(src->scrollAmt1), &scrollAmt)) {
      return batch_result_e::terminate_batch;
    }

    // Take the sum of delta
    dest->scrollAmt1 = util::endian::big(scrollAmt);
    dest->scrollAmt2 = util::endian::big(scrollAmt);
    return batch_result_e::batched;
  }

  /**
   * @brief Batch two horizontal scroll messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e
  batch(PSS_HSCROLL_PACKET dest, PSS_HSCROLL_PACKET src) {
    short scrollAmt;

    // Batching is safe as long as the result doesn't overflow a 16-bit integer
    if (__builtin_add_overflow(util::endian::big(dest->scrollAmount), util::endian::big(src->scrollAmount), &scrollAmt)) {
      return batch_result_e::terminate_batch;
    }

    // Take the sum of delta
    dest->scrollAmount = util::endian::big(scrollAmt);
    return batch_result_e::batched;
  }

  /**
   * @brief Batch two controller state messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e
  batch(PNV_MULTI_CONTROLLER_PACKET dest, PNV_MULTI_CONTROLLER_PACKET src) {
    // Do not allow batching if the active controllers change
    if (dest->activeGamepadMask != src->activeGamepadMask) {
      return batch_result_e::terminate_batch;
    }

    // We can only batch entries for the same controller, but allow batching attempts to continue
    // in case we have more packets for this controller later in the queue.
    if (dest->controllerNumber != src->controllerNumber) {
      return batch_result_e::not_batchable;
    }

    // Do not allow batching if the button state changes on this controller
    if (dest->buttonFlags != src->buttonFlags || dest->buttonFlags2 != src->buttonFlags2) {
      return batch_result_e::terminate_batch;
    }

    // Take the latest state
    *dest = *src;
    return batch_result_e::batched;
  }

  /**
   * @brief Batch two touch messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e
  batch(PSS_TOUCH_PACKET dest, PSS_TOUCH_PACKET src) {
    // Only batch hover or move events
    if (dest->eventType != LI_TOUCH_EVENT_MOVE &&
        dest->eventType != LI_TOUCH_EVENT_HOVER) {
      return batch_result_e::terminate_batch;
    }

    // Don't batch beyond state changing events
    if (src->eventType != LI_TOUCH_EVENT_MOVE &&
        src->eventType != LI_TOUCH_EVENT_HOVER) {
      return batch_result_e::terminate_batch;
    }

    // Batched events must be the same pointer ID
    if (dest->pointerId != src->pointerId) {
      return batch_result_e::not_batchable;
    }

    // The pointer must be in the same state
    if (dest->eventType != src->eventType) {
      return batch_result_e::terminate_batch;
    }

    // Take the latest state
    *dest = *src;
    return batch_result_e::batched;
  }

  /**
   * @brief Batch two touchpad messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e
  batch(PSS_TOUCHPAD_PACKET dest, PSS_TOUCHPAD_PACKET src) {
    // Only batch hover or move events
    if (dest->eventType != LI_TOUCH_EVENT_MOVE &&
        dest->eventType != LI_TOUCH_EVENT_HOVER) {
      return batch_result_e::terminate_batch;
    }

    // Don't batch beyond state changing events
    if (src->eventType != LI_TOUCH_EVENT_MOVE &&
        src->eventType != LI_TOUCH_EVENT_HOVER) {
      return batch_result_e::terminate_batch;
    }

    // Batched events must be the same pointer ID
    if (dest->pointerId != src->pointerId) {
      return batch_result_e::not_batchable;
    }

    // The pointer and physical button must be in the same state
    if (dest->eventType != src->eventType || dest->buttonState != src->buttonState) {
      return batch_result_e::terminate_batch;
    }

    // Take the latest state
    *dest = *src;
    return batch_result_e::batched;
  }

  /**
   * @brief Checks whether every contact in a touchpad frame is a move-only event.
   * @details Only move-only frames are eligible for batching, since state-changing
   *          events (down/up/hover transitions) must be delivered without coalescing.
   * @param packet The touchpad frame packet.
   * @return `true` if the frame has at least one contact and all contacts are move events, `false` otherwise.
   */
  bool
  touchpad_frame_is_move_only(PSS_TOUCHPAD_FRAME_PACKET packet) {
    if (packet->contactCount == 0 || packet->contactCount > SS_TOUCHPAD_FRAME_MAX_CONTACTS) {
      return false;
    }

    for (std::uint8_t i = 0; i < packet->contactCount; i++) {
      if (packet->contacts[i].eventType != LI_TOUCH_EVENT_MOVE) {
        return false;
      }
    }

    return true;
  }

  /**
   * @brief Batch two touchpad frame messages.
   * @details Frames are only batchable when both are move-only and share identical
   *          contact count, button state, rotation, device dimensions, and pointer IDs.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e
  batch(PSS_TOUCHPAD_FRAME_PACKET dest, PSS_TOUCHPAD_FRAME_PACKET src) {
    if (!touchpad_frame_is_move_only(dest)) {
      return batch_result_e::terminate_batch;
    }

    if (!touchpad_frame_is_move_only(src)) {
      return batch_result_e::terminate_batch;
    }

    if (dest->contactCount != src->contactCount ||
        dest->buttonState != src->buttonState ||
        dest->rotation != src->rotation ||
        dest->deviceWidthMm != src->deviceWidthMm ||
        dest->deviceHeightMm != src->deviceHeightMm) {
      return batch_result_e::terminate_batch;
    }

    for (std::uint8_t i = 0; i < dest->contactCount; i++) {
      if (dest->contacts[i].pointerId != src->contacts[i].pointerId) {
        return batch_result_e::not_batchable;
      }
    }

    *dest = *src;
    return batch_result_e::batched;
  }

  /**
   * @brief Batch two pen messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e
  batch(PSS_PEN_PACKET dest, PSS_PEN_PACKET src) {
    // 保留所有落笔采样，仅以新的悬停位置替换队列中已过时的悬停位置。
    if (dest->eventType != LI_TOUCH_EVENT_HOVER) {
      return batch_result_e::terminate_batch;
    }

    // Batched events must be the same type
    if (dest->eventType != src->eventType) {
      return batch_result_e::terminate_batch;
    }

    // Do not allow batching if the button state changes
    if (dest->penButtons != src->penButtons) {
      return batch_result_e::terminate_batch;
    }

    // Do not batch beyond tool changes
    if (dest->toolType != src->toolType) {
      return batch_result_e::terminate_batch;
    }

    // Take the latest state
    *dest = *src;
    return batch_result_e::batched;
  }

  /**
   * @brief Batch two controller touch messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e
  batch(PSS_CONTROLLER_TOUCH_PACKET dest, PSS_CONTROLLER_TOUCH_PACKET src) {
    // Only batch hover or move events
    if (dest->eventType != LI_TOUCH_EVENT_MOVE &&
        dest->eventType != LI_TOUCH_EVENT_HOVER) {
      return batch_result_e::terminate_batch;
    }

    // We can only batch entries for the same controller, but allow batching attempts to continue
    // in case we have more packets for this controller later in the queue.
    if (dest->controllerNumber != src->controllerNumber) {
      return batch_result_e::not_batchable;
    }

    // Don't batch beyond state changing events
    if (src->eventType != LI_TOUCH_EVENT_MOVE &&
        src->eventType != LI_TOUCH_EVENT_HOVER) {
      return batch_result_e::terminate_batch;
    }

    // Batched events must be the same pointer ID
    if (dest->pointerId != src->pointerId) {
      return batch_result_e::not_batchable;
    }

    // The pointer must be in the same state
    if (dest->eventType != src->eventType) {
      return batch_result_e::terminate_batch;
    }

    // Take the latest state
    *dest = *src;
    return batch_result_e::batched;
  }

  /**
   * @brief Batch two controller motion messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e
  batch(PSS_CONTROLLER_MOTION_PACKET dest, PSS_CONTROLLER_MOTION_PACKET src) {
    // We can only batch entries for the same controller, but allow batching attempts to continue
    // in case we have more packets for this controller later in the queue.
    if (dest->controllerNumber != src->controllerNumber) {
      return batch_result_e::not_batchable;
    }

    // Batched events must be the same sensor
    if (dest->motionType != src->motionType) {
      return batch_result_e::not_batchable;
    }

    // Take the latest state
    *dest = *src;
    return batch_result_e::batched;
  }

  /**
   * @brief Batch two input messages.
   * @param dest The original packet to batch into.
   * @param src A later packet to attempt to batch.
   * @return The status of the batching operation.
   */
  batch_result_e
  batch(PNV_INPUT_HEADER dest, PNV_INPUT_HEADER src) {
    // We can only batch if the packet types are the same
    if (dest->magic != src->magic) {
      return batch_result_e::terminate_batch;
    }

    // We can only batch certain message types
    switch (util::endian::little(dest->magic)) {
      case MOUSE_MOVE_REL_MAGIC_GEN5:
        return batch((PNV_REL_MOUSE_MOVE_PACKET) dest, (PNV_REL_MOUSE_MOVE_PACKET) src);
      case MOUSE_MOVE_ABS_MAGIC:
        return batch((PNV_ABS_MOUSE_MOVE_PACKET) dest, (PNV_ABS_MOUSE_MOVE_PACKET) src);
      case SCROLL_MAGIC_GEN5:
        return batch((PNV_SCROLL_PACKET) dest, (PNV_SCROLL_PACKET) src);
      case SS_HSCROLL_MAGIC:
        return batch((PSS_HSCROLL_PACKET) dest, (PSS_HSCROLL_PACKET) src);
      case MULTI_CONTROLLER_MAGIC_GEN5:
        return batch((PNV_MULTI_CONTROLLER_PACKET) dest, (PNV_MULTI_CONTROLLER_PACKET) src);
      case SS_TOUCH_MAGIC:
        return batch((PSS_TOUCH_PACKET) dest, (PSS_TOUCH_PACKET) src);
      case SS_TOUCHPAD_MAGIC:
        return batch((PSS_TOUCHPAD_PACKET) dest, (PSS_TOUCHPAD_PACKET) src);
      case SS_TOUCHPAD_FRAME_MAGIC:
        return batch((PSS_TOUCHPAD_FRAME_PACKET) dest, (PSS_TOUCHPAD_FRAME_PACKET) src);
      case SS_PEN_MAGIC:
        return batch((PSS_PEN_PACKET) dest, (PSS_PEN_PACKET) src);
      case pen_wire::magic: {
        auto *dest_pen = reinterpret_cast<pen_wire::packet_t *>(dest);
        auto *src_pen = reinterpret_cast<pen_wire::packet_t *>(src);
        auto result = batch(&dest_pen->pen, &src_pen->pen);
        if (result == batch_result_e::batched) {
          dest_pen->barrelRoll = src_pen->barrelRoll;
          dest_pen->reserved = src_pen->reserved;
        }
        return result;
      }
      case SS_CONTROLLER_TOUCH_MAGIC:
        return batch((PSS_CONTROLLER_TOUCH_PACKET) dest, (PSS_CONTROLLER_TOUCH_PACKET) src);
      case SS_CONTROLLER_MOTION_MAGIC:
        return batch((PSS_CONTROLLER_MOTION_PACKET) dest, (PSS_CONTROLLER_MOTION_PACKET) src);
      default:
        // Not a batchable message type
        return batch_result_e::terminate_batch;
    }
  }

  /**
   * @brief Called on a thread pool thread to process an input message.
   * @param input The input context pointer.
   */
  void
  passthrough_next_message(std::shared_ptr<input_t> input) {
    // 'entry' backs the 'payload' pointer, so they must remain in scope together
    std::vector<uint8_t> entry;
    PNV_INPUT_HEADER payload;

    // Lock the input queue while batching, but release it before sending
    // the input to the OS. This avoids potentially lengthy lock contention
    // in the control stream thread while input is being processed by the OS.
    {
      std::lock_guard<std::mutex> lg(input->input_queue_lock);

      // If all entries have already been processed, nothing to do
      if (input->input_queue.empty()) {
        return;
      }

      // Pop off the first entry, which we will send
      entry = std::move(input->input_queue.front());
      payload = (PNV_INPUT_HEADER) entry.data();
      input->input_queue.pop_front();

      if (!input->activity_tracker.evaluate(payload, entry.size()).has_value()) {
        return;
      }

      // Try to batch with remaining items on the queue
      auto i = input->input_queue.begin();
      while (i != input->input_queue.end()) {
        auto &batchable_entry = *i;
        auto batchable_payload = (PNV_INPUT_HEADER) batchable_entry.data();

        if (!input->activity_tracker.evaluate(batchable_payload, batchable_entry.size()).has_value()) {
          i = input->input_queue.erase(i);
          continue;
        }

        auto batch_result = batch(payload, batchable_payload);
        if (batch_result == batch_result_e::terminate_batch) {
          // Stop batching
          break;
        }
        else if (batch_result == batch_result_e::batched) {
          // Erase this entry since it was batched
          i = input->input_queue.erase(i);
        }
        else {
          // We couldn't batch this entry, but try to batch later entries.
          i++;
        }
      }
    }

    // Print the final input packet
    input::print((void *) payload);

    const auto activity = input->activity_tracker.evaluate(payload, entry.size());
    const bool should_raise_input_activity =
      config::video.input_activity_boost && activity.value_or(false);

    // Send the batched input to the OS
    switch (util::endian::little(payload->magic)) {
      case MOUSE_MOVE_REL_MAGIC_GEN5:
        passthrough(input, (PNV_REL_MOUSE_MOVE_PACKET) payload);
        break;
      case MOUSE_MOVE_ABS_MAGIC:
        passthrough(input, (PNV_ABS_MOUSE_MOVE_PACKET) payload);
        break;
      case MOUSE_BUTTON_DOWN_EVENT_MAGIC_GEN5:
      case MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5:
        passthrough(input, (PNV_MOUSE_BUTTON_PACKET) payload);
        break;
      case SCROLL_MAGIC_GEN5:
        passthrough(input, (PNV_SCROLL_PACKET) payload);
        break;
      case SS_HSCROLL_MAGIC:
        passthrough(input, (PSS_HSCROLL_PACKET) payload);
        break;
      case KEY_DOWN_EVENT_MAGIC:
      case KEY_UP_EVENT_MAGIC:
        passthrough(input, (PNV_KEYBOARD_PACKET) payload);
        break;
      case UTF8_TEXT_EVENT_MAGIC:
        passthrough((PNV_UNICODE_PACKET) payload);
        break;
      case MULTI_CONTROLLER_MAGIC_GEN5:
        passthrough(input, (PNV_MULTI_CONTROLLER_PACKET) payload);
        break;
      case SS_TOUCH_MAGIC:
        passthrough(input, (PSS_TOUCH_PACKET) payload);
        break;
      case SS_TOUCHPAD_MAGIC:
        passthrough(input, (PSS_TOUCHPAD_PACKET) payload);
        break;
      case SS_TOUCHPAD_FRAME_MAGIC:
        passthrough(input, (PSS_TOUCHPAD_FRAME_PACKET) payload);
        break;
      case SS_PEN_MAGIC:
        passthrough(input, (PSS_PEN_PACKET) payload);
        break;
      case pen_wire::magic: {
        auto *packet = reinterpret_cast<pen_wire::packet_t *>(payload);
        passthrough(input, &packet->pen, pen_wire::decode_roll(packet->barrelRoll));
        break;
      }
      case SS_CONTROLLER_ARRIVAL_MAGIC:
        passthrough(input, (PSS_CONTROLLER_ARRIVAL_PACKET) payload);
        break;
      case SS_CONTROLLER_TOUCH_MAGIC:
        passthrough(input, (PSS_CONTROLLER_TOUCH_PACKET) payload);
        break;
      case SS_CONTROLLER_MOTION_MAGIC:
        passthrough(input, (PSS_CONTROLLER_MOTION_PACKET) payload);
        break;
      case SS_CONTROLLER_BATTERY_MAGIC:
        passthrough(input, (PSS_CONTROLLER_BATTERY_PACKET) payload);
        break;
    }

    if (should_raise_input_activity) {
      input->input_activity_event->raise(std::chrono::steady_clock::now());
    }
  }

  /**
   * @brief Called on the control stream thread to queue an input message.
   * @param input The input context pointer.
   * @param input_data The input message.
   */
  void
  passthrough(std::shared_ptr<input_t> &input, std::vector<std::uint8_t> &&input_data) {
    bool report_pen_barrel_roll = false;
    {
      std::lock_guard<std::mutex> lg(input->input_queue_lock);
      if (input->input_stopped) {
        return;
      }
      if (input_data.size() >= sizeof(NV_INPUT_HEADER)) {
        const auto *header = reinterpret_cast<const NV_INPUT_HEADER *>(input_data.data());
        if (util::endian::little(header->magic) == pen_wire::magic &&
            !pen_wire::valid_size(input_data.size(), header->size)) {
          const auto now = std::chrono::steady_clock::now();
          if (now >= input->next_invalid_pen_warning) {
            input->next_invalid_pen_warning = now + std::chrono::seconds(5);
            BOOST_LOG(warning) << "Dropping invalid barrel-roll pen packet [session_id=" << input->session_id
                               << ", payload_bytes=" << input_data.size()
                               << ", header.size=" << util::endian::big(header->size)
                               << ", expected_payload_bytes=" << sizeof(pen_wire::packet_t)
                               << ", expected_header.size=" << sizeof(pen_wire::packet_t) - sizeof(std::uint32_t)
                               << "] (warnings limited to one per 5 seconds per session)";
          }
          return;
        }
      }
      if (input_data.size() >= sizeof(SS_PEN_PACKET) &&
          util::endian::little(reinterpret_cast<PNV_INPUT_HEADER>(input_data.data())->magic) == SS_PEN_MAGIC) {
        input->pen_roll_probe.reset();
      }
      // Observe every received sample before hover batching can discard it.
      // Keep the probe under the session queue lock and queue the resolved twist.
      if (input_data.size() == sizeof(pen_wire::packet_t)) {
        auto *packet = reinterpret_cast<pen_wire::packet_t *>(input_data.data());
        if (util::endian::little(packet->pen.header.magic) == pen_wire::magic &&
            pen_wire::valid_size(input_data.size(), packet->pen.header.size)) {
          if (!input->pen_barrel_roll_reported) {
            input->pen_barrel_roll_reported = true;
            report_pen_barrel_roll = true;
          }
          auto azimuth = pen_wire::decode_roll(packet->pen.rotation);
          auto roll = input->pen_roll_probe.select(pen_wire::decode_roll(packet->barrelRoll), azimuth);
          packet->barrelRoll = util::endian::little(roll);
        }
      }
      input->input_queue.push_back(std::move(input_data));
    }
    if (report_pen_barrel_roll && input->on_pen_barrel_roll) {
      auto callback = input->on_pen_barrel_roll;
      task_pool.push([callback = std::move(callback)]() { callback(); });
    }
    task_pool.push(passthrough_next_message, input);
  }

  void
  reset_keyboard_keys() {
    std::array<bool, 256> released {};
    int tracked_released = 0;
    for (auto &[key, pressed] : key_press) {
      if (!pressed) {
        continue;
      }

      const auto host_key = static_cast<std::uint16_t>(map_keycode(vk_from_kpid(key) & 0x00FF));
      emit_keyboard_update(host_key, true, flags_from_kpid(key));
      if (host_key < released.size()) {
        released[host_key] = true;
      }
      ++tracked_released;
      pressed = false;
    }

    // A modifier can be down on the host without a tracked entry here (for
    // example a synthetic modifier, or a key-down whose tracking was lost),
    // and a client that disconnects without sending key-up would then leave
    // it latched indefinitely. Releasing a modifier that is not down is a
    // no-op, so sweep every modifier once at session end as a backstop.
    constexpr std::array<std::uint16_t, 11> modifiers {
      VKEY_SHIFT,
      VKEY_LSHIFT,
      VKEY_RSHIFT,
      VKEY_CONTROL,
      VKEY_LCONTROL,
      VKEY_RCONTROL,
      VKEY_MENU,
      VKEY_LMENU,
      VKEY_RMENU,
      VKEY_LWIN,
      VKEY_RWIN,
    };
    for (const auto modifier : modifiers) {
      const auto host_key = static_cast<std::uint16_t>(map_keycode(modifier));
      if (host_key < released.size() && released[host_key]) {
        continue;
      }
      emit_keyboard_update(host_key, true, 0);
      if (host_key < released.size()) {
        released[host_key] = true;
      }
    }

    BOOST_LOG(info) << "Released held keyboard keys on session end [tracked="sv << tracked_released << ']';
  }

  static void
  reset_mouse_buttons() {
    for (int x = 0; x < mouse_press.size(); ++x) {
      if (mouse_press[x]) {
        emit_mouse_button(x, true);
        mouse_press[x] = false;
      }
    }
  }

  void
  reset_input_state() {
    reset_mouse_buttons();
    reset_keyboard_keys();
  }

  void
  reset(std::shared_ptr<input_t> &input) {
    {
      std::lock_guard<std::mutex> lg(input->input_queue_lock);
      input->input_stopped = true;
      input->input_queue.clear();
      input->pen_roll_probe.reset();
    }
    task_pool.cancel(key_press_repeat_id);
    task_pool.cancel(input->mouse_left_button_timeout);

    // Ensure input is synchronous, by using the task_pool
    task_pool.push([input]() {
#ifdef _WIN32
      if (input->client_context) {
        platf::pen_input_t cancel {};
        cancel.eventType = LI_TOUCH_EVENT_CANCEL_ALL;
        platf::pen_update(input->client_context.get(), {}, cancel);
      }
#endif
      reset_input_state();
      // Delayed controller callbacks own the session, so destruction alone cannot
      // cancel them. Invalidate them on the input worker while the session is alive.
      for (auto &gamepad : input->gamepads) {
        gamepad.reset_state();
        if (gamepad.id >= 0) {
          platf::gamepad_update(platf_input, gamepad.id, gamepad.gamepad_state);
        }
      }
    });
  }

  class deinit_t: public platf::deinit_t {
  public:
    ~deinit_t() override {
      platf_input.reset();
    }
  };

  [[nodiscard]] std::unique_ptr<platf::deinit_t>
  init() {
    platf_input = platf::input();

    return std::make_unique<deinit_t>();
  }

  bool
  probe_gamepads() {
    auto input = static_cast<platf::input_t *>(platf_input.get());
    const auto gamepads = platf::supported_gamepads(input);
    for (auto &gamepad : gamepads) {
      if (gamepad.is_enabled && gamepad.name != "auto") {
        return false;
      }
    }
    return true;
  }

  std::shared_ptr<input_t>
  alloc(safe::mail_t mail, std::uint64_t session_id, std::string client_gamepad, std::function<void()> on_pen_barrel_roll) {
    auto input = std::make_shared<input_t>(
      mail->event<input::touch_port_t>(mail::touch_port),
      mail->queue<platf::gamepad_feedback_msg_t>(mail::gamepad_feedback),
      mail->event<std::chrono::steady_clock::time_point>(mail::input_activity),
      session_id,
      std::move(client_gamepad),
      std::move(on_pen_barrel_roll));

    // Workaround to ensure new frames will be captured when a client connects
    task_pool.pushDelayed([]() {
      platf::move_mouse(platf_input, 1, 1);
      platf::move_mouse(platf_input, -1, -1);
    },
      100ms);

    return input;
  }

#ifdef SUNSHINE_TESTS
  namespace testing {
    std::shared_ptr<input_t>
    make_input() {
      auto mail = std::make_shared<safe::mail_raw_t>();
      return std::make_shared<input_t>(
        mail->event<input::touch_port_t>(mail::touch_port),
        mail->queue<platf::gamepad_feedback_msg_t>(mail::gamepad_feedback),
        mail->event<std::chrono::steady_clock::time_point>(mail::input_activity),
        0,
        std::string {});
    }

    void
    set_keyboard_sink(std::function<void(const keyboard_event_t &)> sink) {
      keyboard_sink() = std::move(sink);
    }

    void
    set_mouse_button_sink(std::function<void(int, bool)> sink) {
      mouse_button_sink = std::move(sink);
    }

    void
    send_mouse_button_packet(std::shared_ptr<input_t> &input, std::uint8_t button, bool release) {
      NV_MOUSE_BUTTON_PACKET packet {};
      packet.header.size = util::endian::big<std::uint32_t>(sizeof(packet) - sizeof(packet.header.size));
      packet.header.magic = util::endian::little<std::uint32_t>(release ? MOUSE_BUTTON_UP_EVENT_MAGIC_GEN5 : MOUSE_BUTTON_DOWN_EVENT_MAGIC_GEN5);
      packet.button = button;
      passthrough(input, &packet);
    }

    void
    release_held_mouse_buttons() {
      reset_mouse_buttons();
    }

    void
    send_keyboard_packet(std::shared_ptr<input_t> &input, std::uint16_t key_code,
      std::uint8_t modifiers, std::uint8_t flags, bool release) {
      const auto magic = release ? KEY_UP_EVENT_MAGIC : KEY_DOWN_EVENT_MAGIC;

      NV_KEYBOARD_PACKET packet {};
      packet.header.size = util::endian::big<std::uint32_t>(sizeof(packet) - sizeof(packet.header.size));
      packet.header.magic = util::endian::little(magic);
      packet.keyCode = static_cast<short>(key_code);
      packet.modifiers = static_cast<char>(modifiers);
      packet.flags = static_cast<char>(flags);

      passthrough(input, &packet);
    }

    void
    release_held_keys() {
      reset_keyboard_keys();
    }

    void
    reset_keyboard_state() {
      task_pool.cancel(key_press_repeat_id);
      key_press_repeat_id = nullptr;
      key_press.clear();
    }
  }  // namespace testing
#endif
}  // namespace input
