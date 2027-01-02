/**
 * @file src/platform/windows/dsu_server.h
 * @brief DSU Server头文件，用于接收客户端连接并发送Switch Pro手柄的运动传感器数据
 */

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <thread>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/udp.hpp>

namespace platf {

  // DSU协议基础结构
  #pragma pack(push, 1)  // 确保字节对齐
  
  // DSU协议头部 (16字节) - 匹配cemuhook标准
  struct dsu_header {
    uint32_t magic;          // 0x53555344 (DSUS)
    uint16_t version;        // 协议版本 (1001)
    uint16_t length;         // 数据长度
    uint32_t crc32;          // CRC32校验
    uint32_t client_id;      // 客户端ID
  };

  // SharedResponse结构
  struct dsu_shared_response {
    uint32_t message_type;   // MessageType (0x100001 INFO, 0x100002 DATA)
    uint8_t slot;            // Slot
    uint8_t slot_state;      // SlotState (0=Disconnected, 1=Reserved, 2=Connected)
    uint8_t device_model;    // DeviceModelType (0=None, 1=PartialGyro, 2=FullGyro)
    uint8_t connection_type; // ConnectionType (0=None, 1=USB, 2=Bluetooth)
    uint8_t mac_address[6];  // Array6<byte> MacAddress (6字节数组)
    uint8_t battery_status;  // BatteryStatus (0=NA, 1=Dying, 2=Low, 3=Medium, 4=High, 5=Full, 6=Charging, 7=Charged)
  };

  // 运动数据结构
  struct dsu_motion_data {
    uint64_t motion_timestamp; // 运动时间戳
    float accelerometer_x;   // X轴加速度
    float accelerometer_y;   // Y轴加速度
    float accelerometer_z;   // Z轴加速度
    float gyroscope_pitch;   // X轴角速度
    float gyroscope_yaw;     // Y轴角速度 (注意：Yaw在Roll之前)
    float gyroscope_roll;    // Z轴角速度
  };

  // INFO响应结构 - 组合头部和共享响应
  struct dsu_info_response {
    dsu_header header;           // DSU协议头部
    dsu_shared_response shared;  // 共享响应部分
    uint8_t padding;             // 1字节填充，期望的32字节总大小
  };

  // DATA响应结构 - 组合头部、共享响应和控制器数据
  struct dsu_data_packet {
    dsu_header header;           // DSU协议头部
    dsu_shared_response shared;  // 共享响应部分
    
    // ControllerDataResponse结构
    uint8_t connected;       // 连接状态
    uint32_t packet_id;      // 数据包ID
    uint8_t extra_buttons;   // 额外按钮
    uint8_t main_buttons;    // 主要按钮
    uint16_t ps_extra_input; // PS额外输入
    uint16_t left_stick_xy;  // 左摇杆XY
    uint16_t right_stick_xy; // 右摇杆XY
    uint32_t dpad_analog;    // 方向键模拟
    uint64_t main_buttons_analog; // 主要按钮模拟
    
    uint8_t touch1[6];       // 触摸1数据
    uint8_t touch2[6];       // 触摸2数据
    
    // 运动数据 - 复用运动数据结构
    dsu_motion_data motion;  // 运动数据部分
  };
  #pragma pack(pop)  // 恢复默认字节对齐

  /** Windows DSU server for a local emulator using CemuHook motion input. */
  class dsu_server_t {
  public:
    enum class motion_type_e { accelerometer,
      gyroscope };

    explicit dsu_server_t(uint16_t port = 26760);
    ~dsu_server_t();

    int
    start();
    void
    stop();
    void
    send_motion_data(uint32_t controller_id, motion_type_e type, float x, float y, float z);

    void
    remove_controller(uint32_t controller_id);

    std::optional<boost::asio::ip::udp::endpoint>
    local_endpoint() const;
    size_t
    get_client_count() const;

  private:
    using udp = boost::asio::ip::udp;
    using clock_t = std::chrono::steady_clock;

    static constexpr size_t slot_count = 4;
    static constexpr size_t max_clients = 32;
    static constexpr auto subscription_timeout = std::chrono::seconds(20);

    using lease_array_t = std::array<clock_t::time_point, slot_count>;
    static constexpr auto no_lease = clock_t::time_point::min();
    static constexpr auto empty_leases = [] {
      lease_array_t leases {};
      leases.fill(no_lease);
      return leases;
    }();

    struct subscription_t {
      uint32_t client_id = 0;
      uint32_t packet_counter = 0;
      clock_t::time_point all_slots_until = no_lease;
      lease_array_t slots_until = empty_leases;
      lease_array_t mac_slots_until = empty_leases;
    };

    using mac_address_t = std::array<uint8_t, 6>;
    struct controller_t {
      uint32_t id;
      mac_address_t mac_address;
      dsu_motion_data motion {};
    };

    mac_address_t
    allocate_controller_mac();
    std::optional<uint8_t>
    find_slot(uint32_t controller_id) const;
    std::optional<uint8_t>
    assign_slot(uint32_t controller_id);
    dsu_shared_response
    describe_slot(uint8_t slot, uint32_t message_type) const;
    void
    send_controller_data(uint8_t slot, const dsu_motion_data *motion, clock_t::time_point now);
    void
    server_loop();
    void
    handle_request(const udp::endpoint &peer, std::span<const uint8_t> datagram);
    void
    send_info(const udp::endpoint &peer, uint32_t client_id, uint8_t slot);
    void
    update_subscription(const udp::endpoint &peer, uint32_t client_id, std::span<const uint8_t> payload);
    void
    send_reply(const udp::endpoint &peer, const void *packet, size_t size);
    void
    expire_subscriptions(clock_t::time_point now);

    // Starting and joining the worker is serialized separately so stop() can
    // release the state lock while the worker exits.
    std::mutex lifecycle_mutex_;
    mutable std::mutex state_mutex_;
    boost::asio::io_context io_context_;
    udp::socket socket_ { io_context_ };
    std::thread server_thread_;
    std::map<udp::endpoint, subscription_t> clients_;
    std::array<std::optional<controller_t>, slot_count> controllers_ {};
    std::optional<uint64_t> next_mac_id_;
    bool running_ = false;
    const uint16_t port_;
  };

}  // namespace platf
