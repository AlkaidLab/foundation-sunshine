#pragma once

// All scratch folders of the sparxie tests live under this one root, so the system temp directory holds a
// single folder instead of one per test. Every test still wipes the folder it is about to use, as before;
// nothing is removed on exit, because the test programs can run beside each other (ctest -j) and their
// folders are reused by name on every run.
#include <filesystem>

inline std::filesystem::path
sparxie_test_root() {
  return std::filesystem::temp_directory_path() / "sparxie-test";
}
