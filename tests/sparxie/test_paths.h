#pragma once

// All scratch folders of the sparxie tests live under this one root, so the system temp directory holds a
// single folder instead of one per test. Every test still wipes the folder it is about to use, as before;
// nothing is removed on exit, because the test programs can run beside each other (ctest -j) and their
// folders are reused by name on every run. On Unix the temp directory is shared by every user, so the root
// carries the user id: a root another user made with the usual umask could not be written to.
#include <filesystem>
#include <string>

#ifndef _WIN32
  #include <unistd.h>
#endif

inline std::filesystem::path
sparxie_test_root() {
  auto root = std::filesystem::temp_directory_path() / "sparxie-test";
#ifndef _WIN32
  root += "-" + std::to_string(::geteuid());
#endif
  return root;
}
