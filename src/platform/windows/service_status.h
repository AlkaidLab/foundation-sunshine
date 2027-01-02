#pragma once

#include <windows.h>
#include <winsvc.h>

namespace platf {
  /** Service state, or 0 when the service does not exist or cannot be queried. */
  inline DWORD
  service_state(const wchar_t *name) {
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) return 0;
    DWORD state = 0;
    if (SC_HANDLE service = OpenServiceW(manager, name, SERVICE_QUERY_STATUS)) {
      SERVICE_STATUS status {};
      if (QueryServiceStatus(service, &status)) state = status.dwCurrentState;
      CloseServiceHandle(service);
    }
    CloseServiceHandle(manager);
    return state;
  }
}  // namespace platf
