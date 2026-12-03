#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>

#include <nlohmann/json.hpp>

#ifdef _WIN32
  #include <windows.h>
  #include <aclapi.h>
  #include <sddl.h>
#endif

#include "src/remote_connect/host_key.h"
#include "src/remote_connect/protected_file.h"

namespace {
  using namespace remote_connect::host_key;

  template<std::size_t N>
  std::array<std::uint8_t, N>
  from_hex(const char *text) {
    const std::string digits(text);
    if (digits.size() != 2 * N) throw std::runtime_error("Bad test key");
    std::array<std::uint8_t, N> out {};
    for (std::size_t index = 0; index < N; ++index) {
      out[index] = static_cast<std::uint8_t>(std::stoul(digits.substr(2 * index, 2), nullptr, 16));
    }
    return out;
  }

  // RFC 7748 section 6.1: Alice's key pair.
  const auto alice_private = from_hex<32>("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
  const auto alice_public = from_hex<32>("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");

  std::string
  read_bytes(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    return { (std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>() };
  }

  void
  write_bytes(const std::filesystem::path &path, const std::string &contents) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << contents;
  }

  class HostKeyTest : public ::testing::Test {
  protected:
    void
    SetUp() override {
      const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
      directory_ = std::filesystem::temp_directory_path() / ("sunshine-host-key-" + std::to_string(stamp) + "-" + std::to_string(++sequence_));
      std::filesystem::create_directories(directory_);
      path_ = directory_ / "remote-host-key.json";
    }

    void
    TearDown() override {
      std::error_code ignored;
      std::filesystem::remove_all(directory_, ignored);
    }

    std::filesystem::path
    temporary_path() const {
      auto temporary = path_;
      temporary += L".tmp";
      return temporary;
    }

    std::filesystem::path directory_;
    std::filesystem::path path_;
    inline static std::atomic<unsigned long long> sequence_ = 0;
  };
}  // namespace

TEST_F(HostKeyTest, ThePublicKeyIsTheOneTheCurveGives) {
  const auto public_key = public_key_of(alice_private);

  ASSERT_TRUE(public_key.has_value());
  EXPECT_EQ(*public_key, alice_public);
}

TEST_F(HostKeyTest, AGeneratedKeyIsAUsableKeyAndNoOtherKey) {
  const auto first = generate();
  const auto second = generate();

  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  EXPECT_NE(first->private_key, second->private_key);
  EXPECT_FALSE(std::all_of(first->private_key.begin(), first->private_key.end(), [](std::uint8_t byte) { return byte == 0; }));
  // The public half is the one that belongs to the private half.
  const auto public_key = public_key_of(first->private_key);
  ASSERT_TRUE(public_key.has_value());
  EXPECT_EQ(*public_key, first->public_key);
}

TEST_F(HostKeyTest, AStoredKeyReadsBackTheSameAndLeavesNoTemporaryFile) {
  ASSERT_TRUE(store(path_, alice_private));

  const auto loaded = load(path_);

  ASSERT_EQ(loaded.status, load_status_e::loaded);
  ASSERT_TRUE(loaded.private_key.has_value());
  EXPECT_EQ(*loaded.private_key, alice_private);
  EXPECT_FALSE(std::filesystem::exists(temporary_path()));
}

TEST_F(HostKeyTest, TheFileHoldsThePrivateKeyInHexAndNothingElse) {
  ASSERT_TRUE(store(path_, alice_private));

  const auto document = nlohmann::json::parse(read_bytes(path_));

  ASSERT_TRUE(document.is_object());
  ASSERT_EQ(document.size(), 2u);
  EXPECT_EQ(document.at("version").get<std::int64_t>(), 1);
  EXPECT_EQ(document.at("private_key").get<std::string>(), "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
}

TEST_F(HostKeyTest, AMissingFileIsFreshNotAnError) {
  const auto loaded = load(path_);

  EXPECT_EQ(loaded.status, load_status_e::fresh);
  EXPECT_FALSE(loaded.private_key.has_value());
}

TEST_F(HostKeyTest, ADanglingKeyLinkIsUnreadable) {
  std::error_code error;
  std::filesystem::create_symlink(path_.parent_path() / "absent-key", path_, error);
  if (error) GTEST_SKIP() << error.message();
  EXPECT_EQ(load(path_).status, load_status_e::unreadable);
}

TEST_F(HostKeyTest, TextThatIsNotJsonIsInvalid) {
  write_bytes(path_, "{ not a host key");

  EXPECT_EQ(load(path_).status, load_status_e::invalid);
}

TEST_F(HostKeyTest, AnEmptyFileIsInvalid) {
  write_bytes(path_, "");

  EXPECT_EQ(load(path_).status, load_status_e::invalid);
}

TEST_F(HostKeyTest, AFileFromAnotherVersionIsInvalidRatherThanGuessedAt) {
  write_bytes(path_, R"({"private_key":"77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a","version":2})");

  EXPECT_EQ(load(path_).status, load_status_e::invalid);

  write_bytes(path_, R"({"private_key":"77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a","version":1.5})");
  EXPECT_EQ(load(path_).status, load_status_e::invalid);
}

TEST_F(HostKeyTest, AKeyThatIsNotThirtyTwoHexBytesIsInvalid) {
  for (const auto *key : { "", "77076d0a", "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a00", "zz076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a" }) {
    write_bytes(path_, nlohmann::json { { "version", 1 }, { "private_key", key } }.dump());
    EXPECT_EQ(load(path_).status, load_status_e::invalid) << key;
  }
}

TEST_F(HostKeyTest, AFieldOfTheWrongTypeIsInvalid) {
  write_bytes(path_, R"({"version":"1","private_key":7})");

  EXPECT_EQ(load(path_).status, load_status_e::invalid);
}

// Zero bytes go with a key anyone can compute from, and no host of this
// code ever stores one: such a file is treated as damaged, not as a key.
TEST_F(HostKeyTest, AnAllZeroKeyIsInvalid) {
  const private_key_t zero {};
  const std::string damaged = (nlohmann::json { { "version", 1 }, { "private_key", std::string(64, '0') } }).dump();
  write_bytes(path_, damaged);

  EXPECT_EQ(load(path_).status, load_status_e::invalid);
  EXPECT_FALSE(store(path_, zero)) << "and it is never written";
  EXPECT_EQ(read_bytes(path_), damaged) << "what was there is left as it is";
}

TEST_F(HostKeyTest, AnOversizedFileIsInvalidWithoutBeingParsed) {
  write_bytes(path_, std::string(5000, ' '));

  EXPECT_EQ(load(path_).status, load_status_e::invalid);
}

TEST_F(HostKeyTest, ADirectoryWhereTheKeyShouldBeIsUnreadable) {
  std::filesystem::create_directories(path_);

  EXPECT_EQ(load(path_).status, load_status_e::unreadable);
}

TEST_F(HostKeyTest, StoringIntoAMissingDirectoryFailsAndCreatesNothing) {
  const auto missing = directory_ / "missing" / "remote-host-key.json";

  EXPECT_FALSE(store(missing, alice_private));
  EXPECT_FALSE(std::filesystem::exists(missing.parent_path()));
}

TEST_F(HostKeyTest, StoringReplacesThePreviousKeyAndLeavesNoTemporaryFile) {
  const auto other = generate();
  ASSERT_TRUE(other.has_value());
  ASSERT_TRUE(store(path_, alice_private));
  ASSERT_TRUE(store(path_, other->private_key));

  const auto loaded = load(path_);
  ASSERT_EQ(loaded.status, load_status_e::loaded);
  EXPECT_EQ(*loaded.private_key, other->private_key);
  EXPECT_FALSE(std::filesystem::exists(temporary_path()));
}

#ifdef _WIN32
// Whoever can write the host key can take the host's place for devices that
// wrote its public half down, so it is open only to SYSTEM, administrators
// and its owner, and it does not inherit wider access from its folder.
TEST_F(HostKeyTest, TheKeyIsOpenOnlyToSystemAdministratorsAndItsOwner) {
  ASSERT_TRUE(store(path_, alice_private));

  PSECURITY_DESCRIPTOR descriptor = nullptr;
  PSID owner = nullptr;
  PSID group = nullptr;
  PACL dacl = nullptr;
  const DWORD result = GetNamedSecurityInfoW(
    path_.c_str(),
    SE_FILE_OBJECT,
    OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
    &owner,
    &group,
    &dacl,
    nullptr,
    &descriptor
  );
  ASSERT_EQ(result, ERROR_SUCCESS);
  const auto release = [](void *pointer) { if (pointer) LocalFree(pointer); };

  SECURITY_DESCRIPTOR_CONTROL control = 0;
  DWORD revision = 0;
  ASSERT_TRUE(GetSecurityDescriptorControl(descriptor, &control, &revision));
  EXPECT_TRUE(control & SE_DACL_PROTECTED) << "the key must not inherit access from its folder";

  ASSERT_NE(dacl, nullptr);
  ASSERT_EQ(dacl->AceCount, 3);
  std::set<std::wstring> trustees;
  for (DWORD index = 0; index < dacl->AceCount; ++index) {
    void *ace = nullptr;
    ASSERT_TRUE(GetAce(dacl, index, &ace));
    const auto *header = static_cast<const ACE_HEADER *>(ace);
    EXPECT_EQ(header->AceType, ACCESS_ALLOWED_ACE_TYPE);
    const auto *allowed = static_cast<const ACCESS_ALLOWED_ACE *>(ace);
    EXPECT_EQ(allowed->Mask, FILE_ALL_ACCESS);
    LPWSTR text = nullptr;
    ASSERT_TRUE(ConvertSidToStringSidW(reinterpret_cast<PSID>(const_cast<ULONG *>(&allowed->SidStart)), &text));
    trustees.insert(text);
    release(text);
  }
  // SYSTEM, Administrators, and Owner Rights.
  EXPECT_EQ(trustees, (std::set<std::wstring> { L"S-1-5-18", L"S-1-5-32-544", L"S-1-3-4" }));

  release(descriptor);
}

TEST_F(HostKeyTest, ReplacedRuntimeFilePublishesOnlyWithRestrictedAclAndStaysLocked) {
  const auto path = directory_ / "remote-connect.toml";
  write_bytes(path, "legacy");
  constexpr std::string_view contents = "runtime secret";
  std::unique_ptr<void, decltype(&CloseHandle)> file(
    remote_connect::protected_file::store_locked(path, contents), CloseHandle);
  ASSERT_NE(file, nullptr);
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  PACL dacl = nullptr;
  ASSERT_EQ(GetSecurityInfo(file.get(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
    nullptr, nullptr, &dacl, nullptr, &descriptor), ERROR_SUCCESS);
  std::unique_ptr<void, decltype(&LocalFree)> release_descriptor(descriptor, LocalFree);
  SECURITY_DESCRIPTOR_CONTROL control = 0;
  DWORD revision = 0;
  ASSERT_TRUE(GetSecurityDescriptorControl(descriptor, &control, &revision));
  EXPECT_TRUE(control & SE_DACL_PROTECTED);

  ASSERT_NE(dacl, nullptr);
  ASSERT_EQ(dacl->AceCount, 3);
  std::map<std::wstring, DWORD> access;
  for (DWORD index = 0; index < dacl->AceCount; ++index) {
    void *raw_ace = nullptr;
    ASSERT_TRUE(GetAce(dacl, index, &raw_ace));
    const auto *ace = static_cast<const ACCESS_ALLOWED_ACE *>(raw_ace);
    ASSERT_EQ(ace->Header.AceType, ACCESS_ALLOWED_ACE_TYPE);
    LPWSTR sid = nullptr;
    ASSERT_TRUE(ConvertSidToStringSidW(reinterpret_cast<PSID>(const_cast<ULONG *>(&ace->SidStart)), &sid));
    access.emplace(sid, ace->Mask);
    LocalFree(sid);
  }
  EXPECT_EQ(access, (std::map<std::wstring, DWORD> {
    {L"S-1-5-18", FILE_ALL_ACCESS},
    {L"S-1-5-32-544", FILE_ALL_ACCESS},
    {L"S-1-3-4", READ_CONTROL},
  }));

  LARGE_INTEGER beginning {};
  ASSERT_TRUE(SetFilePointerEx(file.get(), beginning, nullptr, FILE_BEGIN));
  std::array<char, contents.size()> read {};
  DWORD length = 0;
  ASSERT_TRUE(ReadFile(file.get(), read.data(), read.size(), &length, nullptr));
  EXPECT_EQ(std::string_view(read.data(), length), contents);

  const auto overwrite = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  EXPECT_EQ(overwrite, INVALID_HANDLE_VALUE);
  if (overwrite != INVALID_HANDLE_VALUE) CloseHandle(overwrite);
  EXPECT_FALSE(DeleteFileW(path.c_str()));
}
#endif
