/**
 * @file src/platform/run_command.h
 * @brief Declaration for platf::run_command().
 *
 * Kept out of `platform/common.h` to avoid Windows.h / WinSock include-order issues
 * and Boost.Process v1 inline-namespace forward-declaration conflicts.
 */
#pragma once

#include <system_error>

#ifdef _WIN32
  #include <filesystem>

  #include <boost/winapi/basic_types.hpp>
#endif

#include <boost/filesystem/path.hpp>
#include <boost/process/v1.hpp>

namespace platf {
  boost::process::v1::child
  run_command(bool elevated,
              bool interactive,
              const std::string &cmd,
              boost::filesystem::path &working_dir,
              const boost::process::v1::environment &env,
              FILE *file,
              std::error_code &ec,
              boost::process::v1::group *group);

#ifdef _WIN32
  enum class elevated_command_token_e {
    user_session,
    system_session,
  };

  struct suspended_job_process_t {
    boost::winapi::HANDLE_ process;
    boost::winapi::HANDLE_ thread;
  };

  // Create a verified absolute application suspended, with literal arguments
  // and the supplied job. The caller owns both handles and resumes the thread.
  // Only the installed strict runtime may request the service's SYSTEM token.
  suspended_job_process_t
  create_suspended_elevated_process_in_job(const std::filesystem::path &application,
                                          const std::string &cmd,
                                          boost::filesystem::path &working_dir,
                                          const boost::process::v1::environment &env,
                                          std::error_code &ec,
                                          boost::winapi::HANDLE_ job,
                                          elevated_command_token_e token_source,
                                          boost::winapi::HANDLE_ parent_job = nullptr);
#endif
}  // namespace platf

