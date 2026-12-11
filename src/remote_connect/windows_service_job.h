#pragma once

#include <windows.h>
#include <sddl.h>

#include <memory>
#include <string>

namespace remote_connect::windows_service_job {
  inline constexpr wchar_t environment_name[] = L"SUNSHINE_SERVICE_EASYTIER_JOB";
  inline constexpr wchar_t process_environment_name[] = L"SUNSHINE_SERVICE_EASYTIER_PID";
  inline constexpr wchar_t name_prefix[] = L"Global\\SunshineEasyTier-";

  using handle_t = std::unique_ptr<void, decltype(&CloseHandle)>;

  inline handle_t
  create_private_job(const std::wstring &name) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:SYD:P(A;;GA;;;SY)", SDDL_REVISION_1,
                                                              &descriptor, nullptr)) {
      return {nullptr, CloseHandle};
    }
    SECURITY_ATTRIBUTES security {sizeof(security), descriptor, FALSE};
    handle_t job(CreateJobObjectW(&security, name.c_str()), CloseHandle);
    const auto error = GetLastError();
    LocalFree(descriptor);
    if (error == ERROR_ALREADY_EXISTS) job.reset();
    if (!job) SetLastError(error);
    return job;
  }
}  // namespace remote_connect::windows_service_job
