#pragma once

#include "vdd_control_ioctl.h"
#include <atomic>
#include <chrono>
#include <cwchar>
#include <devguid.h>
#include <memory>
#include <setupapi.h>
#include <thread>

namespace display_device::vdd_ioctl::detail {
  // Give a reconnect the same budget as the post-PnP interface probe.
  inline constexpr auto interface_wait = std::chrono::seconds(2);

  // A timed-out Windows call still owns the slot until it actually returns.
  class restart_gate {
  public:
    auto
    try_begin() {
      const auto release = [](std::atomic_bool *flag) { flag->store(false); };
      return std::unique_ptr<std::atomic_bool, decltype(release)> {
        running.exchange(true) ? nullptr : &running, release
      };
    }

    bool
    wait_for(std::chrono::milliseconds limit) const {
      const auto until = std::chrono::steady_clock::now() + limit;
      while (running.load()) {
        if (std::chrono::steady_clock::now() >= until) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
      return true;
    }

  private:
    std::atomic_bool running { false };
  };

  enum class restart_result {
    skipped,
    restarted,
    failed,
  };

  constexpr bool
  usable_grant(const VDD_IDLE_RESTART &grant, DWORD bytes, ULONGLONG now) {
    // Leave one second of margin for PnP to begin before admission reopens.
    return bytes == sizeof(grant) && grant.Size == sizeof(grant) && grant.Version == VDD_IDLE_RESTART_VERSION &&
           grant.Assignments && grant.HandleGrowth && grant.DeadlineTick > now && grant.DeadlineTick - now > 1000;
  }

  // Never start a late PnP operation if discovery or PREPARE stalled.
  inline restart_result
  restart_if_idle(const wchar_t *path, VDD_IDLE_RESTART &grant, DWORD &error, ULONGLONG deadline) {
    if (!path || !*path) {
      return restart_result::skipped;
    }

    struct device_set {
      HDEVINFO value;
      ~device_set() {
        if (value != INVALID_HANDLE_VALUE) {
          SetupDiDestroyDeviceInfoList(value);
        }
      }
    } devices { SetupDiCreateDeviceInfoList(nullptr, nullptr) };

    // Bind the PnP operation to the exact interface granting the reservation.
    // Never select a GPU by display name or by enumeration order.
    SP_DEVICE_INTERFACE_DATA iface {};
    iface.cbSize = sizeof(iface);
    if (devices.value == INVALID_HANDLE_VALUE ||
        !SetupDiOpenDeviceInterfaceW(devices.value, path, 0, &iface) ||
        !IsEqualGUID(iface.InterfaceClassGuid, GUID_DEVINTERFACE_ZAKO_VDD_CONTROL)) {
      return restart_result::skipped;
    }

    SP_DEVINFO_DATA node {};
    node.cbSize = sizeof(node);
    DWORD required = 0;
    SetupDiGetDeviceInterfaceDetailW(devices.value, &iface, nullptr, 0, &required, &node);
    const auto detail_error = GetLastError();
    wchar_t ids[256] {};
    DWORD type = 0;
    if (detail_error != ERROR_INSUFFICIENT_BUFFER || !IsEqualGUID(node.ClassGuid, GUID_DEVCLASS_DISPLAY) ||
        !SetupDiGetDeviceRegistryPropertyW(devices.value, &node, SPDRP_HARDWAREID, &type,
          reinterpret_cast<PBYTE>(ids), sizeof(ids) - sizeof(wchar_t), nullptr) ||
        type != REG_MULTI_SZ || _wcsicmp(ids, L"ROOT\\ZAKOVDD") != 0) {
      return restart_result::skipped;
    }
    SP_DEVINSTALL_PARAMS_W params {};
    params.cbSize = sizeof(params);
    if (!SetupDiGetDeviceInstallParamsW(devices.value, &node, &params)) {
      return restart_result::skipped;
    }
    params.Flags |= DI_QUIETINSTALL;
    if (!SetupDiSetDeviceInstallParamsW(devices.value, &node, &params)) {
      return restart_result::skipped;
    }

    SP_PROPCHANGE_PARAMS change {};
    change.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
    change.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
    change.StateChange = DICS_PROPCHANGE;
    change.Scope = DICS_FLAG_CONFIGSPECIFIC;
    if (!SetupDiSetClassInstallParamsW(devices.value, &node, &change.ClassInstallHeader, sizeof(change))) {
      return restart_result::skipped;
    }

    auto control = [path](DWORD code, void *out, DWORD size, DWORD &returned) {
      HANDLE device = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION, nullptr);
      if (device == INVALID_HANDLE_VALUE) {
        return false;
      }
      const BOOL ok = DeviceIoControl(device, code, nullptr, 0, out, size, &returned, nullptr);
      CloseHandle(device);  // A live control handle can veto device removal.
      return ok != FALSE;
    };

    DWORD bytes = 0;
    if (GetTickCount64() >= deadline || !control(IOCTL_VDD_PREPARE_IDLE_RESTART, &grant, sizeof(grant), bytes)) {
      return restart_result::skipped;
    }

    // No retry, disable/enable fallback, or system reboot. Release admission
    // immediately on failure. A crashed controller's reservation also expires.
    if (GetTickCount64() >= deadline) {
      error = ERROR_TIMEOUT;
    }
    else if (!usable_grant(grant, bytes, GetTickCount64())) {
      error = ERROR_INVALID_DATA;
    }
    else if (!SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, devices.value, &node)) {
      error = GetLastError();
    }
    else {
      if (SetupDiGetDeviceInstallParamsW(devices.value, &node, &params) && (params.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART))) {
        error = ERROR_SUCCESS_REBOOT_REQUIRED;
      }
      else {
        // PnP can return before the driver publishes its new interface.
        const auto until = std::chrono::steady_clock::now() + interface_wait;
        do {
          if (control(IOCTL_VDD_PING, nullptr, 0, bytes)) {
            return restart_result::restarted;
          }
          Sleep(50);
        } while (std::chrono::steady_clock::now() < until);
        error = ERROR_NOT_READY;
      }
    }
    control(IOCTL_VDD_CANCEL_IDLE_RESTART, nullptr, 0, bytes);
    return restart_result::failed;
  }
}  // namespace display_device::vdd_ioctl::detail
