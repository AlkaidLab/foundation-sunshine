/**
 * @file tests/nvenc/log_severity_stub.cpp
 * @brief Standalone definitions of Sunshine's severity loggers for the NVENC probe.
 *
 * The probe links the NVENC sources without the rest of the daemon, so it has to provide the
 * severity logger objects itself; no sink is installed, which just means the messages are dropped.
 */
#include "src/logging_severity.h"

boost::log::sources::severity_logger<int> verbose;
boost::log::sources::severity_logger<int> debug;
boost::log::sources::severity_logger<int> info;
boost::log::sources::severity_logger<int> warning;
boost::log::sources::severity_logger<int> error;
boost::log::sources::severity_logger<int> fatal;
