// The host platform layer off Windows: the art refresh's HTTPS fetch, the image decoders and the process/volume queries the store front uses. The Windows half has
// its own tests (test_host.cpp), so everything here is Linux-only.
#ifndef _WIN32
  #include "src/sparxie/art.h"
  #include "src/sparxie/platform.h"
  #include <algorithm>
  #include <fstream>
  #include <string>
  #include <gtest/gtest.h>
namespace {
  std::string
  my_comm() {
    std::ifstream file("/proc/self/comm");
    std::string name;
    std::getline(file, name);
    return name;
  }
}  // namespace
TEST(HostPlatformLinux, HttpGetRefusesPlainHttp) {
  // The Windows half requires INTERNET_SCHEME_HTTPS; a launcher's art never travels in the clear.
  EXPECT_EQ(sparxie::host_http_get("http://example.com/art.webp"), std::nullopt);
  EXPECT_EQ(sparxie::host_http_get("ftp://example.com/art.webp"), std::nullopt);
}

TEST(HostPlatformLinux, HttpPostRefusesPlainHttp) {
  EXPECT_EQ(sparxie::host_http_post_json("http://example.com/index.json", "{}"), std::nullopt);
}

TEST(HostPlatformLinux, HttpHonoursCancellationBeforeConnecting) {
  bool cancelled = false;
  EXPECT_EQ(sparxie::host_http_get("https://example.invalid/", [&cancelled] { return cancelled; }), std::nullopt);
  cancelled = true;
  EXPECT_EQ(sparxie::host_http_get("https://example.com/", [&cancelled] { return cancelled; }), std::nullopt);
}

TEST(HostPlatformLinux, DecodesPngThroughStbImage) {
  sparxie::Rgba source;
  source.w = 7;
  source.h = 5;
  source.px.assign(static_cast<std::size_t>(source.w * source.h * 4), 90);
  const std::vector<std::uint8_t> png = sparxie::encode_png(source);
  ASSERT_FALSE(png.empty());

  std::string diagnostic = "stale";
  const sparxie::Rgba decoded = sparxie::host_decode_image(std::string_view(reinterpret_cast<const char *>(png.data()), png.size()), &diagnostic);
  EXPECT_EQ(decoded.w, source.w);
  EXPECT_EQ(decoded.h, source.h);
  EXPECT_EQ(decoded.px.size(), source.px.size());
  EXPECT_TRUE(diagnostic.empty());
}

TEST(HostPlatformLinux, ReportsWhyADecodeFailed) {
  std::string diagnostic;
  const std::string_view garbage = "not an image";
  EXPECT_TRUE(sparxie::host_decode_image(garbage, &diagnostic).px.empty());
  EXPECT_FALSE(diagnostic.empty());
  EXPECT_TRUE(sparxie::host_decode_webp(garbage).px.empty());
}

TEST(HostPlatformLinux, RejectsAWebpHeaderWithoutData) {
  // A RIFF/WEBP header that carries no decodable image: the decoder must answer empty rather than a half-filled picture.
  const std::string truncated = std::string("RIFF\x08\x00\x00\x00WEBPVP8 ", 16) + std::string(8, '\0');
  EXPECT_TRUE(sparxie::host_decode_webp(truncated).px.empty());
}

TEST(HostPlatformLinux, SeesItsOwnProcess) {
  const std::string comm = my_comm();
  ASSERT_FALSE(comm.empty());
  EXPECT_TRUE(sparxie::host_process_running({ comm }));
  EXPECT_TRUE(sparxie::host_process_running({ "/usr/bin/" + comm }));
  EXPECT_FALSE(sparxie::host_process_running({ "sparxie-no-such-image-2f1c" }));
  EXPECT_FALSE(sparxie::host_process_running({}));
}

TEST(HostPlatformLinux, ListsTheRootVolume) {
  const std::vector<sparxie::BrowseEntry> roots = sparxie::host_list_roots();
  ASSERT_FALSE(roots.empty());
  EXPECT_EQ(roots.front().path, "/");
  EXPECT_EQ(roots.front().kind, "drive");
  EXPECT_FALSE(roots.front().known);
}
#endif
