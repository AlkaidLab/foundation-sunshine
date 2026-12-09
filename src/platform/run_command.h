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
    current_process,
    system_session,
  };

  // Start a verified absolute application with literal arguments and the caller's
  // environment. In service mode, use the requested token source. The token
  // must have administrator access, and the child is created inside the supplied job.
  boost::process::v1::child
  run_elevated_command_in_job(const std::filesystem::path &application,
                              const std::string &cmd,
                              boost::filesystem::path &working_dir,
                              const boost::process::v1::environment &env,
                              std::error_code &ec,
                              boost::winapi::HANDLE_ job,
                              elevated_command_token_e token_source,
                              boost::winapi::HANDLE_ parent_job = nullptr);
#endif
}  // namespace platf

