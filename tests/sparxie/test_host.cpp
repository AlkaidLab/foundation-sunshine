#include "src/sparxie/host.h"
#include "src/sparxie/hoyo_settings.h"
#include "src/sparxie/install.h"
#include "src/sparxie/region.h"
#include "tests/sparxie/pe_fixture.h"
#include "src/sparxie/platform.h"
#include "src/sparxie/art_refresh_job.h"
#include "src/sparxie/art_path.h"
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <cmath>
#include <memory>
#include <future>
#include <gtest/gtest.h>
#ifdef _WIN32
  #include <windows.h>
  #include <src/webp/decode.h>
#endif
namespace fs = std::filesystem;
namespace {
  sparxie::HostEnv
  env_at(const fs::path &root) {
    sparxie::HostEnv env;
    env.host_data = root / "host";
    env.data_dir = root / "sparxie-data";
    env.apps_file = root / "apps.json";
    env.covers_dir = root / "covers";
    env.install_root = root / "install";
    return env;
  }
  // a picture with some texture (diagonal stripes of 4 px, 40 up and down around the colour): the host refuses a blank or one-colour background, as real art never is
  sparxie::Rgba
  textured(int w, int h, int r, int g, int b) {
    sparxie::Rgba image;
    image.w = w;
    image.h = h;
    image.px.assign(static_cast<std::size_t>(w * h * 4), 255);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        const int d = ((x / 4 + y / 4) % 2) ? 40 : -40;
        const std::size_t at = static_cast<std::size_t>((y * w + x) * 4);
        image.px[at] = static_cast<std::uint8_t>(std::clamp(r + d, 0, 255));
        image.px[at + 1] = static_cast<std::uint8_t>(std::clamp(g + d, 0, 255));
        image.px[at + 2] = static_cast<std::uint8_t>(std::clamp(b + d, 0, 255));
      }
    return image;
  }

  sparxie::Rgba
  solid(int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    sparxie::Rgba image;
    image.w = w;
    image.h = h;
    image.px.assign(static_cast<std::size_t>(w * h * 4), 0);
    for (int i = 0; i < w * h; ++i) {
      image.px[i * 4] = r;
      image.px[i * 4 + 1] = g;
      image.px[i * 4 + 2] = b;
      image.px[i * 4 + 3] = 255;
    }
    return image;
  }
}  // namespace
TEST(ArtworkPaths, RejectsUntrustedComponentsAndEscapingFiles) {
  EXPECT_TRUE(sparxie::valid_art_install("genshin-cn"));
  EXPECT_TRUE(sparxie::valid_art_install("endfield-global"));
  EXPECT_TRUE(sparxie::valid_art_install("starrail-cn-2"));
  EXPECT_TRUE(sparxie::valid_art_install("starrail-cn-2", "starrail", "cn"));
  EXPECT_FALSE(sparxie::valid_art_install("starrail-cn-2", "starrail", "global"));
  for (const auto id : { "../genshin-cn", "..\\genshin-cn", "C:\\games", "genshin-cn/../x", "unknown-cn" }) {
    EXPECT_FALSE(sparxie::valid_art_install(id)) << id;
  }
  EXPECT_TRUE(sparxie::valid_art_version(""));
  EXPECT_TRUE(sparxie::valid_art_version("abc-123_v2"));
  for (const auto version : { "..", "../secret", "..\\secret", "C:\\secret", "a/b", "a\\b" }) {
    EXPECT_FALSE(sparxie::valid_art_version(version)) << version;
  }
  EXPECT_FALSE(sparxie::valid_art_version(std::string("safe\0bad", 8)));

  const fs::path root = fs::temp_directory_path() / "sparxie-art-path-boundary";
  fs::remove_all(root);
  fs::create_directories(root / "art" / "genshin-cn");
  { std::ofstream(root / "art" / "genshin-cn" / "icon.png") << "image"; }
  { std::ofstream(root / "secret.png") << "secret"; }
  EXPECT_TRUE(sparxie::art_file_within(root / "art", root / "art" / "genshin-cn" / "icon.png"));
  EXPECT_FALSE(sparxie::art_file_within(root / "art", root / "art" / ".." / "secret.png"));
  std::error_code ec;
  fs::create_symlink(root / "secret.png", root / "art" / "genshin-cn" / "link.png", ec);
  if (!ec) EXPECT_FALSE(sparxie::art_file_within(root / "art", root / "art" / "genshin-cn" / "link.png"));
  fs::remove_all(root);
}

TEST(ArtworkPaths, RefreshDoesNotWriteMetadataForInjectedInstallPath) {
  const fs::path root = fs::temp_directory_path() / "sparxie-art-injected-install";
  fs::remove_all(root);
  fs::create_directories(root);
  auto env = env_at(root);
  const fs::path victim = root / "outside.json";
  { std::ofstream(victim) << "sentinel"; }
  const sparxie::json apps = { { "apps", sparxie::json::array({ { { "sparxie", { { "install", (root / "outside").string() }, { "game", "genshin" }, { "region", "cn" } } } } }) } };
  { std::ofstream(env.apps_file) << apps.dump(); }
  const auto offline = [](const std::string &) -> std::optional<std::string> { return std::nullopt; };
  sparxie::refresh_official(env, offline, [](std::string_view) { return sparxie::Rgba {}; });
  std::ifstream in(victim);
  EXPECT_EQ(std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()), "sentinel");
  in.close();
  fs::remove_all(root);
}

TEST(ArtRefreshJob, ConcurrentRequestsShareOneJobAndFailureCanRetry) {
  sparxie::ArtRefreshJob job;
  std::promise<void> release;
  const auto gate = release.get_future().share();
  std::atomic<int> calls { 0 };
  const auto work = [&](const std::atomic_bool &) {
    ++calls;
    gate.wait();
    return sparxie::json { { "ok", true }, { "updated", 2 } };
  };
  const auto first = job.request(work);
  std::vector<std::future<sparxie::json>> requests;
  for (int i = 0; i < 16; ++i) {
    requests.push_back(std::async(std::launch::async, [&]() { return job.request(work); }));
  }
  for (auto &request : requests) {
    const auto reply = request.get();
    EXPECT_EQ(reply["state"], "checking");
    EXPECT_EQ(reply["jobId"], first["jobId"]);
  }
  EXPECT_EQ(job.status()["state"], "checking");
  release.set_value();
  const auto wait_ready = [&]() {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (job.status()["state"] == "checking" && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
  };
  wait_ready();
  EXPECT_EQ(calls.load(), 1);
  EXPECT_EQ(job.status()["state"], "ready");
  EXPECT_EQ(job.status()["updated"], 2);
  job.request([](const std::atomic_bool &) {
    return sparxie::json { { "ok", true }, { "updated", 1 }, { "skipped", sparxie::json::array({ "genshin-cn" }) } };
  });
  wait_ready();
  EXPECT_EQ(job.status()["state"], "cached");
  EXPECT_EQ(job.status()["updated"], 1);
  job.request([](const std::atomic_bool &) {
    return sparxie::json { { "ok", true }, { "networkFailed", true } };
  });
  wait_ready();
  EXPECT_EQ(job.status()["state"], "cached");
  job.request([](const std::atomic_bool &) -> sparxie::json { throw std::runtime_error("test failure"); });
  wait_ready();
  EXPECT_EQ(job.status()["state"], "failed");
  EXPECT_EQ(job.status(first["jobId"].get<std::uint64_t>())["updated"], 2) << "later jobs must not hide a completed result from its poller";
  job.request(work);
  wait_ready();
  EXPECT_EQ(job.status()["state"], "ready");
  EXPECT_EQ(calls.load(), 2);
  EXPECT_EQ(job.status(99999)["state"], "expired");
}

TEST(ArtRefreshJob, ShutdownCancelsAndJoinsTheWorkerAndRejectsNewWork) {
  sparxie::ArtRefreshJob job;
  std::promise<void> started;
  std::atomic_bool ended { false };
  job.request([&](const std::atomic_bool &cancelled) {
    started.set_value();
    while (!cancelled.load()) {
      std::this_thread::yield();
    }
    ended = true;
    return sparxie::json { { "ok", true } };
  });
  EXPECT_EQ(started.get_future().wait_for(std::chrono::seconds(5)), std::future_status::ready);
  job.stop();
  EXPECT_TRUE(ended.load());
  EXPECT_EQ(job.status()["state"], "stopped");
  bool ran = false;
  EXPECT_EQ(job.request([&](const std::atomic_bool &) {
    ran = true;
    return sparxie::json::object();
  })["state"], "stopped");
  EXPECT_FALSE(ran);
}

TEST(ArtRefreshJob, ForceRequestsDuringAutomaticCheckAreCoalescedAndRunAfterIt) {
  sparxie::ArtRefreshJob job;
  std::promise<void> started;
  std::promise<void> release;
  auto gate = release.get_future().share();
  std::atomic<int> forced { 0 };
  auto automatic = job.request([&](const std::atomic_bool &) {
    started.set_value();
    gate.wait();
    return sparxie::json { { "ok", true }, { "updated", 1 } };
  });
  ASSERT_EQ(started.get_future().wait_for(std::chrono::seconds(5)), std::future_status::ready);
  auto force = [&](const std::atomic_bool &) {
    ++forced;
    return sparxie::json { { "ok", true }, { "updated", 2 } };
  };
  EXPECT_EQ(job.request(force, true)["jobId"], automatic["jobId"]);
  EXPECT_EQ(job.request(force, true)["jobId"], automatic["jobId"]);
  release.set_value();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (job.status()["state"] == "checking" && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  EXPECT_EQ(forced.load(), 1);
  EXPECT_EQ(job.status()["state"], "ready");
  EXPECT_EQ(job.status()["updated"], 3);
}

TEST(Art, VersionWindowScheduleAndCompose) {
  EXPECT_EQ(sparxie::art_version_of("https://cdn.example/a/abc123def.webp?x=1"), "abc123def");
  sparxie::Rgba background = solid(90, 60, 0, 0, 0);
  for (int y = 0; y < 60; ++y) {
    background.px[(y * 90 + 70) * 4] = 255;
    background.px[(y * 90 + 70) * 4 + 1] = 255;
    background.px[(y * 90 + 70) * 4 + 2] = 255;
  }
  EXPECT_GT(sparxie::cover_window_x(background), 20);
  const sparxie::Rgba cover = sparxie::compose_cover(background, solid(10, 4, 255, 0, 0));
  EXPECT_EQ(cover.w, 600);
  EXPECT_EQ(cover.h, 900);
  sparxie::Rgba wide = solid(120, 100, 1, 2, 3);
  wide.px[(16 * 120) * 4] = 9;
  const sparxie::Rgba banner = sparxie::crop_banner(wide);
  EXPECT_EQ(banner.w, 120);
  EXPECT_LT(banner.h, banner.w);
  EXPECT_EQ(banner.px[0], 9);
  EXPECT_FALSE(sparxie::encode_png(cover).empty());
  const auto start = std::chrono::system_clock::time_point { std::chrono::hours(10) };
  EXPECT_TRUE(sparxie::art_check_due({}, start));
  EXPECT_FALSE(sparxie::art_check_due(start, start + std::chrono::minutes(16)));
  EXPECT_FALSE(sparxie::art_check_due(start, start + std::chrono::hours(24) - std::chrono::seconds(1)));
  EXPECT_TRUE(sparxie::art_check_due(start, start + std::chrono::hours(24)));
  EXPECT_TRUE(sparxie::art_check_due(start, start - std::chrono::seconds(1))) << "clock rollback must not postpone checks indefinitely";
  sparxie::json games;
  games["data"]["games"] = sparxie::json::array();
  sparxie::json game;
  game["biz"] = "hk4e_cn";
  game["display"]["icon"]["url"] = "https://cdn/icon.png";
  game["display"]["logo"]["url"] = "https://cdn/logo.png";
  game["display"]["background"] = nullptr;
  games["data"]["games"].push_back(game);
  sparxie::json basic;
  sparxie::json info;
  info["game"]["biz"] = "hk4e_cn";
  sparxie::json bg;
  bg["background"]["url"] = "https://cdn/carousel_HASH.webp";
  info["backgrounds"].push_back(bg);
  basic["data"]["game_info_list"].push_back(info);
  const auto urls = sparxie::art_urls_from_payload(games, basic, "hk4e_cn", true);
  EXPECT_EQ(urls.version, "carousel_HASH");
  EXPECT_EQ(urls.icon, "https://cdn/icon.png");
}
TEST(Host, CreateImportWarningAndArt) {
  const fs::path root = fs::temp_directory_path() / "sparxie-host-flow";
  fs::remove_all(root);
  fs::create_directories(root / "game" / "YuanShen_Data" / "Plugins");
  {
    std::ofstream out(root / "game" / "YuanShen.exe");
    out << "x";
  }
  {
    std::ofstream out(root / "game" / "YuanShen_Data" / "Plugins" / "PCGameSDK.dll");
    out << "x";
  }
  sparxie::HostEnv env = env_at(root);
  fs::create_directories(root / "install" / "components" / "sparxie");
  {
    std::ofstream out(root / "install" / "components" / "sparxie" / "Sparxie.exe");
    out << "x";
  }
  {
    std::ofstream out(root / "install" / "components" / "sparxie" / "component.json");
    sparxie::json body;
    body["version"] = "0.9.0";
    out << body.dump();
  }
  auto status = sparxie::component_status(env);
  EXPECT_TRUE(status.body["installed"]);
  EXPECT_FALSE(status.body["warned"]);
  EXPECT_FALSE(status.body["statement"].get<std::string>().empty());
  env.process_running = [](const std::vector<std::string> &) { return true; };
  auto blocked = sparxie::create_app(env, { { "path", (root / "game").string() }, { "mode", "touch" }, { "name", "Genshin" } });
  EXPECT_EQ(blocked.status.error_code, "sparxie_running");
  env.process_running = [](const std::vector<std::string> &) { return false; };
  auto created = sparxie::create_app(env, { { "path", (root / "game" / "YuanShen.exe").string() }, { "mode", "touch" }, { "name", "Genshin bili" } });
  EXPECT_TRUE(created.status.ok) << created.status.error;
  EXPECT_TRUE(created.body["wrote"]);
  EXPECT_EQ(created.body["app"]["sparxie"]["region"], "bili");
  EXPECT_NE(created.body["app"]["cmd"].get<std::string>().find("--profile"), std::string::npos);
  EXPECT_NE(created.body["app"]["cmd"].get<std::string>().find("--sparxie"), std::string::npos);
  EXPECT_TRUE(created.body["app"]["sparxie"]["launchTemplateProvisional"]);
  auto pc = sparxie::create_app(env, { { "path", (root / "game").string() }, { "mode", "pc" }, { "name", "Genshin pad" } });
  EXPECT_TRUE(pc.status.ok) << pc.status.error;
  EXPECT_FALSE(pc.body["wrote"]);
  EXPECT_EQ(pc.body["write_back"]["state"], "skipped");
  EXPECT_NE(pc.body["app"]["cmd"].get<std::string>().find("YuanShen.exe"), std::string::npos);
  auto profiles = sparxie::list_profiles(env);
  EXPECT_EQ(profiles.body["profiles"].size(), 1u);
  auto imported = sparxie::import_apps(env, { { "ids", { profiles.body["profiles"][0]["id"] } } });
  EXPECT_TRUE(imported.status.ok) << imported.status.error;
  EXPECT_EQ(imported.body["apps"].size(), 1u);
  const auto original_apps_file = env.apps_file;
  env.apps_file = root / "damaged-apps.json";
  for (const std::string damaged : {"{", "[]", R"({"apps":{"invalid":true}})"}) {
    std::ofstream(env.apps_file) << damaged;
    const auto writes = env.apps_writes;
    const auto refused = sparxie::import_apps(env, { { "ids", { profiles.body["profiles"][0]["id"] } } });
    EXPECT_FALSE(refused.status.ok);
    EXPECT_EQ(refused.status.error_code, "apps_read_failed");
    EXPECT_EQ(env.apps_writes, writes);
    std::ifstream in(env.apps_file);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(in), {}), damaged);
  }
  env.apps_file = original_apps_file;
  auto ack = sparxie::acknowledge_warning(env);
  EXPECT_TRUE(ack.body["warned"]);
  EXPECT_FALSE(ack.body["statement"].get<std::string>().empty());
  status = sparxie::component_status(env);
  EXPECT_TRUE(status.body["warned"]);
  EXPECT_FALSE(status.body["statement"].get<std::string>().empty());
  sparxie::ArtUrls urls;
  urls.version = "poster1";
  auto art = sparxie::publish_art(env, "genshin-bili", urls, textured(30, 30, 20, 40, 60), solid(8, 4, 255, 255, 255), solid(4, 4, 1, 2, 3));
  EXPECT_TRUE(art.status.ok) << art.status.error;
  auto custom = sparxie::set_cover(env, 0, "custom");
  EXPECT_TRUE(custom.status.ok) << custom.status.error;
  auto custom_only = sparxie::json::parse(std::ifstream(env.apps_file));
  custom_only["apps"] = sparxie::json::array({custom_only["apps"][0]});
  std::ofstream(env.apps_file) << custom_only.dump();
  urls.version = "poster2";
  auto again = sparxie::publish_art(env, "genshin-bili", urls, textured(30, 30, 9, 9, 9), solid(8, 4, 1, 1, 1), {});
  EXPECT_TRUE(again.status.ok);
  EXPECT_EQ(again.body["updated"], 0);
  std::ifstream apps_in(env.apps_file);
  sparxie::json apps;
  apps_in >> apps;
  EXPECT_EQ(apps["apps"][0]["sparxie"]["artVersion"], urls.version);
  EXPECT_EQ(apps["apps"][0]["sparxie"]["artUpdated"], urls.version);
  EXPECT_EQ(apps["apps"][0]["image-path"], custom_only["apps"][0]["image-path"]);
  EXPECT_EQ(apps["apps"][0]["sparxie"]["cover"], "custom");
  EXPECT_EQ(apps["apps"][0].value("image-path", std::string()).find("poster2"), std::string::npos);
}
namespace {
  // width and height from the IHDR of a PNG file; {0, 0} when it is not one
  std::pair<int, int>
  png_size(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    unsigned char head[24] = {};
    in.read(reinterpret_cast<char *>(head), sizeof(head));
    if (in.gcount() < 24 || head[1] != 'P' || head[2] != 'N' || head[3] != 'G') return { 0, 0 };
    const auto be = [&](int at) { return (head[at] << 24) | (head[at + 1] << 16) | (head[at + 2] << 8) | head[at + 3]; };
    return { be(16), be(20) };
  }

  // width, height and the sampling byte of the first component (0x11: 4:4:4, 0x22: 4:2:0) from the SOF0 of a JPEG file; zeros when it is not one
  struct JpegInfo {
    int w = 0, h = 0, sampling = 0;
    bool jpeg = false;
  };
  JpegInfo
  jpeg_info(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    JpegInfo info;
    if (bytes.size() < 4 || static_cast<unsigned char>(bytes[0]) != 0xFF || static_cast<unsigned char>(bytes[1]) != 0xD8) return info;
    info.jpeg = true;
    for (std::size_t at = 2; at + 9 < bytes.size();) {
      if (static_cast<unsigned char>(bytes[at]) != 0xFF) { ++at; continue; }
      const unsigned char marker = static_cast<unsigned char>(bytes[at + 1]);
      if (marker == 0xC0) {
        info.h = (static_cast<unsigned char>(bytes[at + 5]) << 8) | static_cast<unsigned char>(bytes[at + 6]);
        info.w = (static_cast<unsigned char>(bytes[at + 7]) << 8) | static_cast<unsigned char>(bytes[at + 8]);
        info.sampling = static_cast<unsigned char>(bytes[at + 11]);
        return info;
      }
      if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) { at += 2; continue; }
      at += 2 + ((static_cast<unsigned char>(bytes[at + 2]) << 8) | static_cast<unsigned char>(bytes[at + 3]));
    }
    return info;
  }

  // a logo canvas of 416x234 with a striped block of bw x bh at an off-centre place (the launcher logos sit in a padded canvas, and have no opaque plate: the stripes
  // leave half of the block transparent)
  sparxie::Rgba
  block_logo(int bw, int bh, std::uint8_t value) {
    sparxie::Rgba logo;
    logo.w = 416;
    logo.h = 234;
    logo.px.assign(static_cast<std::size_t>(logo.w * logo.h * 4), 0);
    for (int y = 40; y < 40 + bh; ++y)
      for (int x = 30; x < 30 + bw; ++x)
        for (int c = 0; c < 4; ++c) logo.px[static_cast<std::size_t>((y * logo.w + x) * 4 + c)] = c == 3 ? ((x - 30) / 6 % 2 == 0 ? 255 : 0) : value;
    return logo;
  }

  // the bounding box of the pixels of the hero that differ from the plain backdrop by more than 60 in some channel
  sparxie::HeroBox
  lit_box(const sparxie::Rgba &hero, int backdrop) {
    int x0 = hero.w, y0 = hero.h, x1 = -1, y1 = -1;
    for (int y = 0; y < hero.h; ++y)
      for (int x = 0; x < hero.w; ++x)
        if (std::abs(hero.px[static_cast<std::size_t>((y * hero.w + x) * 4)] - backdrop) > 60) {
          x0 = std::min(x0, x);
          y0 = std::min(y0, y);
          x1 = std::max(x1, x);
          y1 = std::max(y1, y);
        }
    if (x1 < 0) return {};
    return { x0, y0, x1 - x0 + 1, y1 - y0 + 1 };
  }
}  // namespace

TEST(Hero, IsA16By9PosterOfThePlainFrameNotAStrip) {
  // a 16:9 background is taken whole and scaled to 1920x1080: the pixel at the top-left corner is the background's, not a body part cut at 16 percent down
  sparxie::Rgba background = solid(2560, 1440, 10, 20, 30);
  background.px[0] = 200;
  const sparxie::Rgba hero = sparxie::compose_hero(background, {});
  EXPECT_EQ(hero.w, 1920);
  EXPECT_EQ(hero.h, 1080);
  EXPECT_EQ(hero.px.size(), static_cast<std::size_t>(1920 * 1080 * 4));
  EXPECT_GT(hero.px[0], 10) << "the first row of the frame is in the poster";
  // a background smaller than 1080p keeps its own size (no enlargement)
  const sparxie::Rgba small = sparxie::compose_hero(solid(800, 450, 1, 2, 3), {});
  EXPECT_EQ(small.w, 800);
  EXPECT_EQ(small.h, 450);
  EXPECT_FALSE(sparxie::encode_png(hero).empty());
  EXPECT_TRUE(sparxie::compose_hero(sparxie::Rgba {}, {}).px.empty());
}

TEST(Hero, AnOddBackgroundIsCroppedAroundTheDetailNotTheCentre) {
  // 3200x1000 (wider than 16:9): the window slides to the side with the detail
  sparxie::Rgba wide = solid(3200, 1000, 20, 20, 20);
  for (int y = 0; y < 1000; ++y)
    for (int x = 2300; x < 3200; ++x) wide.px[static_cast<std::size_t>((y * 3200 + x) * 4)] = static_cast<std::uint8_t>((x + y) % 2 ? 250 : 5);
  const sparxie::Rgba hero = sparxie::compose_hero(wide, {});
  EXPECT_NEAR(hero.w * 9, hero.h * 16, 16) << "16:9";
  int detail = 0;
  for (int x = 0; x < hero.w; ++x) detail += hero.px[static_cast<std::size_t>((hero.h / 2 * hero.w + x) * 4)] != 20 ? 1 : 0;
  EXPECT_GT(detail, hero.w / 3) << "the window holds the detailed side";
  // 1600x1600 (taller): 16:9 as well
  sparxie::Rgba tall = solid(1600, 1600, 20, 20, 20);
  for (int y = 1100; y < 1600; ++y)
    for (int x = 0; x < 1600; ++x) tall.px[static_cast<std::size_t>((y * 1600 + x) * 4)] = static_cast<std::uint8_t>((x + y) % 2 ? 250 : 5);
  const sparxie::Rgba tall_hero = sparxie::compose_hero(tall, {});
  EXPECT_EQ(tall_hero.w * 9, tall_hero.h * 16);
  int bottom_detail = 0;
  for (int x = 0; x < tall_hero.w; ++x) bottom_detail += tall_hero.px[static_cast<std::size_t>(((tall_hero.h - 2) * tall_hero.w + x) * 4)] != 20 ? 1 : 0;
  EXPECT_GT(bottom_detail, tall_hero.w / 2) << "the window holds the detailed rows";
}

TEST(Hero, TheLogoIsLargeCentredAndInsideTheSafeAreaAboveTheTitleScrim) {
  const sparxie::Rgba background = solid(2560, 1440, 30, 30, 30);
  for (const auto &size : std::vector<std::pair<int, int>> { { 129, 101 }, { 225, 80 }, { 292, 89 }, { 60, 60 } }) {
    const sparxie::Rgba logo = block_logo(size.first, size.second, 255);
    const sparxie::Rgba hero = sparxie::compose_hero(background, logo);
    const sparxie::HeroBox box = sparxie::hero_logo_box(hero.w, hero.h, logo);
    ASSERT_GT(box.w, 0);
    // horizontally centred
    EXPECT_NEAR(box.x + box.w / 2.0, hero.w / 2.0, 2.0);
    // inside the part above the client's bottom title scrim
    EXPECT_GE(box.y, static_cast<int>(hero.h * sparxie::kHeroSafeTop));
    EXPECT_LE(box.y + box.h, static_cast<int>(hero.h * sparxie::kHeroSafeBottom));
    // large, not a corner mark: a third of the width or a quarter of the height
    EXPECT_TRUE(box.w >= hero.w * 3 / 10 || box.h >= hero.h / 4) << size.first << "x" << size.second;
    // and the drawn pixels are where the box says
    const sparxie::HeroBox drawn = lit_box(hero, 30);
    EXPECT_NEAR(drawn.x, box.x, 3);
    EXPECT_NEAR(drawn.y, box.y, 3);
    EXPECT_NEAR(drawn.w, box.w, 6);
    EXPECT_NEAR(drawn.h, box.h, 6);
  }
  EXPECT_EQ(sparxie::hero_logo_box(1920, 1080, sparxie::Rgba {}).w, 0);
}

TEST(Hero, ABackdropCloseToTheLogoIsDimmedSoftlyAndOnlyBehindIt) {
  // a white logo on a near-white backdrop: dimmed behind the logo, the corners keep the backdrop
  const sparxie::Rgba bright = solid(2560, 1440, 235, 235, 235);
  const sparxie::Rgba logo = block_logo(129, 101, 255);
  const sparxie::Rgba hero = sparxie::compose_hero(bright, logo);
  const sparxie::HeroBox box = sparxie::hero_logo_box(hero.w, hero.h, logo);
  const auto at = [&](int x, int y) { return static_cast<int>(hero.px[static_cast<std::size_t>((y * hero.w + x) * 4)]); };
  EXPECT_EQ(at(5, 5), 235) << "corner untouched";
  EXPECT_EQ(at(hero.w - 6, hero.h - 6), 235) << "the title scrim area untouched";
  const int beside = at(box.x - box.w / 5, box.y + box.h / 2);
  EXPECT_LT(beside, 235) << "dimmed just beside the logo";
  EXPECT_GE(beside, 235 * 5 / 10) << "subtle, not a black box";
  // a white logo on a dark backdrop needs nothing
  const sparxie::Rgba dark = solid(2560, 1440, 20, 20, 20);
  EXPECT_EQ(sparxie::compose_hero(dark, logo).px[static_cast<std::size_t>((box.y + box.h / 2) * hero.w * 4 + (box.x - box.w / 5) * 4)], 20);
  // a logo on its own opaque black plate loses the plate (the mark alone, as the bilibili logo is), and is set apart by the same shadow
  sparxie::Rgba plate = solid(416, 234, 0, 0, 0);
  for (int y = 90; y < 140; ++y)
    for (int x = 150; x < 260; ++x)
      for (int c = 0; c < 3; ++c) plate.px[static_cast<std::size_t>((y * 416 + x) * 4 + c)] = 255;
  EXPECT_TRUE(sparxie::logo_has_plate(plate));
  EXPECT_FALSE(sparxie::logo_has_plate(logo));
  const sparxie::Rgba cut = sparxie::logo_without_plate(plate);
  EXPECT_EQ(cut.px[static_cast<std::size_t>((10 * 416 + 10) * 4 + 3)], 0) << "the plate is transparent";
  EXPECT_EQ(cut.px[static_cast<std::size_t>((100 * 416 + 200) * 4 + 3)], 255) << "the mark stays";
  EXPECT_EQ(cut.px[static_cast<std::size_t>((100 * 416 + 200) * 4)], 255);
  const sparxie::Rgba plated = sparxie::compose_hero(bright, plate);
  const sparxie::HeroBox plate_box = sparxie::hero_logo_box(plated.w, plated.h, plate);
  ASSERT_GT(plate_box.w, 0);
  EXPECT_LT(plate_box.w, plated.w / 2) << "the box is the mark, not the 416x234 plate";
  EXPECT_EQ(plated.px[static_cast<std::size_t>(((plate_box.y + plate_box.h / 2) * plated.w + plate_box.x - plate_box.w / 2) * 4)], 235) << "no black plate around it";
  EXPECT_GT(sparxie::logo_visible_area(logo), 0);
  EXPECT_GT(sparxie::logo_visible_area(logo), sparxie::logo_visible_area(plate) / 1) << "129x101 stripes' bounding box is bigger than the 110x50 mark";
  EXPECT_EQ(sparxie::logo_visible_area(sparxie::Rgba {}), 0);
  // a dark logo on a dark backdrop is lifted
  const sparxie::Rgba dark_logo = block_logo(129, 101, 0);
  const sparxie::Rgba lifted = sparxie::compose_hero(solid(2560, 1440, 40, 40, 40), dark_logo);
  EXPECT_GT(lifted.px[static_cast<std::size_t>(((box.y + box.h / 2) * lifted.w + box.x - box.w / 5) * 4)], 40);
}

TEST(Hero, TheJpegIsAFractionOfThePngAndKeepsTheColour) {
  sparxie::Rgba image = solid(640, 360, 10, 20, 30);
  for (int y = 100; y < 200; ++y)
    for (int x = 200; x < 400; ++x) {
      image.px[static_cast<std::size_t>((y * 640 + x) * 4)] = 250;
      image.px[static_cast<std::size_t>((y * 640 + x) * 4 + 1)] = 30;
      image.px[static_cast<std::size_t>((y * 640 + x) * 4 + 2)] = 30;
    }
  const auto jpeg = sparxie::encode_jpeg(image, sparxie::kHeroJpegQuality);
  ASSERT_GT(jpeg.size(), 4u);
  EXPECT_EQ(jpeg[0], 0xFF);
  EXPECT_EQ(jpeg[1], 0xD8);
  EXPECT_LT(jpeg.size(), sparxie::encode_png(image).size() * 2) << "sane";
  EXPECT_TRUE(sparxie::encode_jpeg(sparxie::Rgba {}, 90).empty());
}

TEST(Hero, ABackgroundThatReportsAlphaZeroIsStillOpaqueArt) {
  // the pre-fix poster weighted every pixel by the alpha a decoder reported: a lossless WebP that comes back with alpha 0 made the whole hero black (and a transparent cover)
  sparxie::Rgba background = textured(2560, 1440, 120, 100, 140);
  for (std::size_t i = 3; i < background.px.size(); i += 4) background.px[i] = 0;
  const sparxie::Rgba hero = sparxie::compose_hero(background, {});
  EXPECT_FALSE(sparxie::image_is_blank(hero));
  EXPECT_NEAR(hero.px[static_cast<std::size_t>((540 * hero.w + 960) * 4 + 1)], 100, 41);
  EXPECT_EQ(hero.px[3], 255);
  const sparxie::Rgba cover = sparxie::compose_cover(background, {});
  EXPECT_EQ(cover.px[static_cast<std::size_t>((450 * cover.w + 300) * 4 + 3)], 255) << "the cover is opaque too";
  EXPECT_FALSE(sparxie::image_is_blank(cover));
}

TEST(Hero, BlankPicturesAreRecognised) {
  EXPECT_TRUE(sparxie::image_is_blank(sparxie::Rgba {}));
  sparxie::Rgba zeros;
  zeros.w = 1920;
  zeros.h = 1080;
  zeros.px.assign(static_cast<std::size_t>(1920 * 1080 * 4), 0);
  EXPECT_TRUE(sparxie::image_is_blank(zeros)) << "all zeros";
  EXPECT_TRUE(sparxie::image_is_blank(solid(640, 360, 200, 90, 40))) << "one colour";
  sparxie::Rgba black_with_logo = solid(1920, 1080, 0, 0, 0);
  for (int y = 400; y < 500; ++y)
    for (int x = 700; x < 1200; ++x) black_with_logo.px[static_cast<std::size_t>((y * 1920 + x) * 4)] = black_with_logo.px[static_cast<std::size_t>((y * 1920 + x) * 4 + 1)] = black_with_logo.px[static_cast<std::size_t>((y * 1920 + x) * 4 + 2)] = 255;
  EXPECT_TRUE(sparxie::image_is_blank(black_with_logo)) << "a black poster with a logo on it";
  EXPECT_FALSE(sparxie::image_is_blank(textured(640, 360, 120, 100, 140)));
  EXPECT_FALSE(sparxie::image_is_blank(textured(640, 360, 30, 30, 40))) << "dark art is art";
  // the JPEG heroes
  const auto good = sparxie::encode_jpeg(textured(640, 360, 120, 100, 140), 90);
  const auto black = sparxie::encode_jpeg(solid(640, 360, 0, 0, 0), 90);
  EXPECT_FALSE(sparxie::jpeg_is_blank(std::string_view(reinterpret_cast<const char *>(good.data()), good.size())));
  EXPECT_TRUE(sparxie::jpeg_is_blank(std::string_view(reinterpret_cast<const char *>(black.data()), black.size())));
  EXPECT_TRUE(sparxie::jpeg_is_blank("not a jpeg"));
  EXPECT_TRUE(sparxie::jpeg_is_blank({}));
}

TEST(Hero, ABlankBackgroundPublishesNothingAndKeepsThePrevious) {
  const fs::path root = fs::temp_directory_path() / "sparxie-host-blank";
  fs::remove_all(root);
  sparxie::HostEnv env = env_at(root);
  std::vector<std::string> warnings;
  env.warn = [&](const std::string &message) { warnings.push_back(message); };
  sparxie::json apps;
  apps["apps"] = sparxie::json::array();
  sparxie::json app;
  app["name"] = "Star Rail";
  app["sparxie"]["install"] = "starrail-cn";
  app["sparxie"]["cover"] = "official";
  apps["apps"].push_back(app);
  fs::create_directories(env.apps_file.parent_path());
  std::ofstream(env.apps_file) << apps.dump();
  sparxie::ArtUrls urls;
  urls.version = "v1";
  ASSERT_TRUE(sparxie::publish_art(env, "starrail-cn", urls, textured(1280, 720, 120, 100, 140), block_logo(210, 100, 255), {}).status.ok);
  const fs::path hero = env.host_data / "posters" / "starrail-cn" / "hero.jpg";
  const auto read = [](const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  };
  const std::string before = read(hero);
  const auto cover_before = fs::directory_iterator(env.covers_dir)->path();
  const std::string cover_bytes = read(cover_before);
  ASSERT_FALSE(before.empty());
  // a later refresh whose decoder returns zeros
  sparxie::Rgba zeros;
  zeros.w = 2560;
  zeros.h = 1440;
  zeros.px.assign(static_cast<std::size_t>(2560 * 1440 * 4), 0);
  urls.version = "v2";
  const auto blank = sparxie::publish_art(env, "starrail-cn", urls, zeros, block_logo(210, 100, 255), {});
  EXPECT_FALSE(blank.status.ok);
  EXPECT_EQ(read(hero), before) << "the good poster is kept";
  EXPECT_FALSE(fs::exists(env.covers_dir / "sparxie-starrail-cn-v2.png")) << "no blank cover";
  EXPECT_EQ(read(cover_before), cover_bytes);
  EXPECT_EQ(sparxie::publish_hero(env, "starrail-cn", zeros, block_logo(210, 100, 255)), -1);
  EXPECT_EQ(read(hero), before);
  EXPECT_GE(warnings.size(), 2u);
}

#ifdef _WIN32
TEST(Hero, TheRealStarRailBackgroundDecodesAndComposesOnWindows) {
  // the lossless WebP (VP8L) of the Star Rail launcher background, as the host cached it: the hero of a test host came out black from it
  std::ifstream in(std::string(SPARXIE_FIXTURES_DIR) + "/starrail-cn-bg.webp", std::ios::binary);
  ASSERT_TRUE(in.good()) << "fixture missing";
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const sparxie::Rgba bundled = sparxie::host_decode_webp(bytes);
  ASSERT_EQ(bundled.w, 2560);
  ASSERT_EQ(bundled.h, 1440);
  EXPECT_FALSE(sparxie::image_is_blank(bundled));
  EXPECT_EQ(sparxie::host_decode_webp("invalid WebP").w, 0);
  EXPECT_EQ(sparxie::host_decode_webp(std::string_view(bytes.data(), bytes.size() / 2)).w, 0);
  ASSERT_GE(bytes.size(), 25u);
  ASSERT_EQ(bytes.compare(12, 4, "VP8L"), 0);
  std::string oversized = bytes;
  const std::uint32_t dimensions = 9999u | (9999u << 14);
  for (int i = 0; i < 4; ++i) {
    oversized[21 + i] = static_cast<char>((dimensions >> (8 * i)) & 0xff);
  }
  int width = 0, height = 0;
  ASSERT_TRUE(WebPGetInfo(reinterpret_cast<const std::uint8_t *>(oversized.data()), oversized.size(), &width, &height));
  ASSERT_EQ(width, 10000);
  ASSERT_EQ(height, 10000);
  EXPECT_EQ(sparxie::host_decode_webp(oversized).w, 0);
  std::string diagnostic;
  EXPECT_EQ(sparxie::host_decode_image("RIFFxxxxWEBPbad", &diagnostic).w, 0);
  EXPECT_NE(diagnostic.find("libwebp decode failed"), std::string::npos);
  const sparxie::Rgba background = sparxie::host_decode_image(bytes);
  ASSERT_EQ(background.w, 2560);
  ASSERT_EQ(background.h, 1440);
  double alpha = 0;
  for (std::size_t i = 3; i < background.px.size(); i += 4) alpha += background.px[i];
  std::cout << "[ info ] decoded alpha mean " << alpha / (static_cast<double>(background.px.size()) / 4) << "\n";
  EXPECT_FALSE(sparxie::image_is_blank(background)) << "WIC returned a blank picture for the lossless WebP";
  const sparxie::Rgba hero = sparxie::compose_hero(background, block_logo(210, 100, 255));
  EXPECT_FALSE(sparxie::image_is_blank(hero));
  // the same with an alpha of zero (what a host process may get from the codec): still the art
  sparxie::Rgba transparent = background;
  for (std::size_t i = 3; i < transparent.px.size(); i += 4) transparent.px[i] = 0;
  EXPECT_FALSE(sparxie::image_is_blank(sparxie::compose_hero(transparent, block_logo(210, 100, 255))));
}
#endif

#ifdef _WIN32
// A diagnostic, not a gate: SPARXIE_PROBE_POSTERS names a copy of a host's posters folder (the cached pictures of an installed host); the refresh composes every hero from it with the REAL
// image decoder and no network, and the heroes must not be blank. It is how the black Star Rail posters of a test host were reproduced.
TEST(Hero, TheCachedPicturesOfARealHostComposeNoBlankHero) {
  const char *posters = std::getenv("SPARXIE_PROBE_POSTERS");
  if (!posters) GTEST_SKIP() << "SPARXIE_PROBE_POSTERS is not set";
  const fs::path root = fs::temp_directory_path() / "sparxie-host-probe";
  fs::remove_all(root);
  sparxie::HostEnv env = env_at(root);
  std::vector<std::string> warnings;
  env.warn = [&](const std::string &message) { warnings.push_back(message); std::cout << "[ warn ] " << message << "\n"; };
  fs::create_directories(env.host_data);
  fs::copy(posters, env.host_data / "posters", fs::copy_options::recursive);
  for (const auto &entry : fs::recursive_directory_iterator(env.host_data / "posters"))
    if (entry.path().filename() == "hero.jpg") fs::remove(entry.path());
  auto offline = [](const std::string &) -> std::optional<std::string> { return std::nullopt; };
  const auto result = sparxie::refresh_official(env, offline, [](std::string_view bytes) { return sparxie::host_decode_image(bytes); });
  std::cout << "[ info ] " << result.body.dump() << "\n";
  int checked = 0;
  for (const auto &entry : fs::recursive_directory_iterator(env.host_data / "posters")) {
    if (entry.path().filename() != "hero.jpg") continue;
    std::ifstream in(entry.path(), std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::cout << "[ info ] " << entry.path().parent_path().filename().string() << " hero " << bytes.size() << " bytes, blank " << sparxie::jpeg_is_blank(bytes) << "\n";
    EXPECT_FALSE(sparxie::jpeg_is_blank(bytes)) << entry.path();
    ++checked;
  }
  EXPECT_GT(checked, 0);
}
#endif

TEST(Hero, PublishWritesTheLandscapeJpegBesideTheKeptBanner) {
  const fs::path root = fs::temp_directory_path() / "sparxie-host-hero";
  fs::remove_all(root);
  sparxie::HostEnv env = env_at(root);
  sparxie::json apps;
  apps["apps"] = sparxie::json::array();
  sparxie::json app;
  app["name"] = "Zzz";
  app["sparxie"]["install"] = "zzz-cn";
  app["sparxie"]["cover"] = "official";
  apps["apps"].push_back(app);
  fs::create_directories(env.apps_file.parent_path());
  std::ofstream(env.apps_file) << apps.dump();
  sparxie::ArtUrls urls;
  urls.version = "v1";
  const auto art = sparxie::publish_art(env, "zzz-cn", urls, textured(2560, 1440, 30, 60, 90), block_logo(225, 80, 255), {});
  ASSERT_TRUE(art.status.ok);
  const fs::path hero = env.host_data / "posters" / "zzz-cn" / "hero.jpg";
  const JpegInfo info = jpeg_info(hero);
  EXPECT_TRUE(info.jpeg);
  EXPECT_EQ(info.w, 1920);
  EXPECT_EQ(info.h, 1080);
  EXPECT_EQ(info.sampling, 0x11) << "4:4:4: the thin strokes of a logo keep their colour";
  EXPECT_LT(fs::file_size(hero), 1500u * 1024u) << "a JPEG, not several MB of PNG";
  EXPECT_FALSE(fs::exists(env.host_data / "posters" / "zzz-cn" / "hero.png"));
  EXPECT_TRUE(fs::exists(env.host_data / "posters" / "zzz-cn" / "banner.png")) << "kept for the banner slot";
  std::ifstream in(env.apps_file);
  sparxie::json after;
  in >> after;
  EXPECT_EQ(after["apps"][0]["hero"], hero.string());
}

TEST(Host, RefreshUsesContentHashAndSkipsCustom) {
  const fs::path root = fs::temp_directory_path() / "sparxie-host-refresh";
  fs::remove_all(root);
  sparxie::HostEnv env = env_at(root);
  sparxie::json apps;
  apps["apps"] = sparxie::json::array();
  sparxie::json app;
  app["name"] = "Genshin";
  app["sparxie"]["install"] = "genshin-cn";
  app["sparxie"]["game"] = "genshin";
  app["sparxie"]["region"] = "cn";
  app["sparxie"]["cover"] = "custom";
  apps["apps"].push_back(app);
  fs::create_directories(root);
  {
    std::ofstream out(env.apps_file);
    out << apps.dump();
  }
  int background_downloads = 0;
  bool background_online = true;
  auto get_url = [&](const std::string &url) -> std::optional<std::string> {
    if (url.find("getGames") != std::string::npos) {
      sparxie::json body;
      body["data"]["games"][0]["biz"] = "hk4e_cn";
      body["data"]["games"][0]["display"]["background"]["url"] = "https://cdn/posterHASH.webp";
      body["data"]["games"][0]["display"]["logo"]["url"] = "https://cdn/logo.png";
      body["data"]["games"][0]["display"]["icon"]["url"] = "https://cdn/icon.png";
      return body.dump();
    }
    if (url == "https://cdn/posterHASH.webp") {
      ++background_downloads;
      if (!background_online) {
        return std::nullopt;
      }
    }
    return std::string("img");
  };
  auto decode = [](std::string_view bytes) {
    if (bytes == "broken") {
      return sparxie::Rgba {};
    }
    return textured(16, 16, 10, 20, 30);
  };
  auto first = sparxie::refresh_official(env, get_url, decode);
  EXPECT_TRUE(first.status.ok) << first.body.dump();
  // the stored application's poster, and the national-biz poster of the bilibili client (its own cache): the payload here answers only hk4e_cn
  // the two HoYoverse answers plus a placeholder card for every title and
  // region this fixture's transport does not answer for
  EXPECT_EQ(first.body["updated"], 15);
  const int first_downloads = background_downloads;
  auto second = sparxie::refresh_official(env, get_url, decode);
  EXPECT_EQ(second.body["updated"], 0);
  EXPECT_EQ(background_downloads, first_downloads);

  const fs::path cache = env.host_data / "posters" / "genshin-cn";
  sparxie::json index;
  {
    std::ifstream index_in(cache / "index.json");
    index_in >> index;
  }
  const std::string version = index.at("version").get<std::string>();
  const fs::path cover = env.covers_dir / ("sparxie-genshin-cn-" + version + ".png");
  const fs::path background = cache / (version + "-background.bin");
  ASSERT_TRUE(fs::is_regular_file(cover));
  ASSERT_TRUE(fs::is_regular_file(background));
  fs::remove(cover);
  sparxie::refresh_official(env, get_url, decode);
  EXPECT_TRUE(fs::is_regular_file(cover)) << "the cached background restores a missing cover";
  EXPECT_EQ(background_downloads, first_downloads) << "the source picture was already cached";
  fs::remove(cover);
  auto offline = [](const std::string &) -> std::optional<std::string> { return std::nullopt; };
  sparxie::refresh_official(env, offline, decode);
  EXPECT_TRUE(fs::is_regular_file(cover)) << "the cover can be restored without network access";
  fs::remove(cover);
  {
    // a newer cache of another version must not answer the restore: the index
    // records this version, so its own background is the one composed from
    std::ofstream newer(cache / "other-version-background.bin", std::ios::binary);
    newer << "broken";
  }
  fs::last_write_time(cache / "other-version-background.bin", fs::last_write_time(background) + std::chrono::seconds(1));
  sparxie::refresh_official(env, offline, decode);
  EXPECT_TRUE(fs::is_regular_file(cover)) << "the recorded version's background restores the cover, not a newer one of another version";
  fs::remove(cache / "other-version-background.bin");
  {
    std::ofstream empty_cover(cover, std::ios::binary | std::ios::trunc);
  }
  sparxie::refresh_official(env, get_url, decode);
  EXPECT_GT(fs::file_size(cover), 0u) << "an empty cover is restored from the cached background";
  EXPECT_EQ(background_downloads, first_downloads);

  {
    std::ofstream empty(background, std::ios::binary | std::ios::trunc);
  }
  sparxie::refresh_official(env, get_url, decode);
  EXPECT_EQ(background_downloads, first_downloads + 1);
  ASSERT_TRUE(fs::is_regular_file(background));
  EXPECT_GT(fs::file_size(background), 0u) << "a successful download replaces an empty cache entry";
  sparxie::refresh_official(env, get_url, decode);
  EXPECT_EQ(background_downloads, first_downloads + 1) << "a healthy cache does not download again";
  {
    bool temp_left = false;
    std::error_code ec;
    for (const auto &entry : fs::directory_iterator(cache, ec)) {
      if (entry.path().filename().string().find(".tmp-") != std::string::npos) {
        temp_left = true;
      }
    }
    EXPECT_FALSE(temp_left) << "an atomic cache write leaves no temp files behind";
  }
  const fs::path logo = cache / (version + "-logo.bin");
  ASSERT_TRUE(fs::exists(logo));
  {
    std::ofstream altered_logo(logo, std::ios::binary | std::ios::trunc);
    altered_logo << "altered-but-decodable";
  }
  fs::remove(background);
  sparxie::refresh_official(env, get_url, decode);
  EXPECT_EQ(background_downloads, first_downloads + 2);
  EXPECT_TRUE(fs::is_regular_file(background)) << "a missing background is downloaded again";
  {
    std::ifstream repaired_logo(logo, std::ios::binary);
    EXPECT_EQ(std::string((std::istreambuf_iterator<char>(repaired_logo)), std::istreambuf_iterator<char>()), "img") << "a mismatched cached logo is replaced instead of trusting its altered hash";
  }
  sparxie::refresh_official(env, get_url, decode);
  EXPECT_EQ(background_downloads, first_downloads + 2);
  {
    std::ofstream broken(background, std::ios::binary | std::ios::trunc);
    broken << "broken";
  }
  sparxie::refresh_official(env, get_url, decode);
  EXPECT_EQ(background_downloads, first_downloads + 2) << "existing outputs do not require decoding the cached source";
  fs::remove(cover);
  background_online = false;
  sparxie::refresh_official(env, get_url, decode);
  EXPECT_EQ(background_downloads, first_downloads + 3);
  EXPECT_FALSE(fs::exists(cover));
  EXPECT_TRUE(fs::is_regular_file(cache / "hero.jpg")) << "a working poster stays available while the download fails";
  background_online = true;
  sparxie::refresh_official(env, get_url, decode);
  EXPECT_EQ(background_downloads, first_downloads + 4);
  EXPECT_TRUE(fs::is_regular_file(cover)) << "a corrupt cached background is replaced before restoring the cover";
  {
    std::ifstream repaired(background, std::ios::binary);
    EXPECT_EQ(std::string((std::istreambuf_iterator<char>(repaired)), std::istreambuf_iterator<char>()), "img");
  }
  sparxie::refresh_official(env, get_url, decode);
  EXPECT_EQ(background_downloads, first_downloads + 4);
#ifdef _WIN32
  {
    SCOPED_TRACE("A locked corrupt source remains pending after the outputs recover");
    const auto read_index = [&]() {
      sparxie::json record;
      std::ifstream index_in(cache / "index.json");
      index_in >> record;
      return record;
    };
    {
      std::ofstream broken(background, std::ios::binary | std::ios::trunc);
      broken << "broken";
    }
    fs::remove(cover);
    // Readers that omit FILE_SHARE_DELETE allow the decode but deny replacement.
    HANDLE handle = CreateFileW(background.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(handle, INVALID_HANDLE_VALUE);
    std::unique_ptr<void, decltype(&CloseHandle)> locked(handle, &CloseHandle);
    const int before_repair = background_downloads;
    sparxie::refresh_official(env, get_url, decode);
    EXPECT_EQ(background_downloads, before_repair + 1);
    ASSERT_TRUE(fs::is_regular_file(cover)) << "the downloaded bytes still repair the cover";
    EXPECT_TRUE(read_index().value("backgroundCachePending", false));
    {
      std::ifstream source(background, std::ios::binary);
      EXPECT_EQ(std::string((std::istreambuf_iterator<char>(source)), std::istreambuf_iterator<char>()), "broken");
    }
    // Read the persisted state through a fresh environment, as after a restart.
    auto restarted_env = env_at(root);
    sparxie::refresh_official(restarted_env, get_url, decode);
    EXPECT_EQ(background_downloads, before_repair + 2) << "complete outputs must not suppress the pending repair";
    EXPECT_TRUE(read_index().value("backgroundCachePending", false));
    for (const auto &entry : fs::directory_iterator(cache)) {
      EXPECT_EQ(entry.path().filename().string().find(".tmp-"), std::string::npos);
    }
    locked.reset();
    background_online = false;
    sparxie::refresh_official(restarted_env, get_url, decode);
    EXPECT_TRUE(read_index().value("backgroundCachePending", false)) << "a failed download preserves the pending repair";
    EXPECT_TRUE(fs::is_regular_file(cover));
    background_online = true;
    sparxie::refresh_official(restarted_env, get_url, decode);
    EXPECT_EQ(background_downloads, before_repair + 4);
    EXPECT_FALSE(read_index().value("backgroundCachePending", false));
    {
      std::ifstream source(background, std::ios::binary);
      EXPECT_EQ(std::string((std::istreambuf_iterator<char>(source)), std::istreambuf_iterator<char>()), "img");
    }
    const int after_repair = background_downloads;
    sparxie::refresh_official(restarted_env, get_url, decode);
    EXPECT_EQ(background_downloads, after_repair) << "successful repair stops further downloads";
    fs::remove(cover);
    sparxie::refresh_official(restarted_env, offline, decode);
    EXPECT_TRUE(fs::is_regular_file(cover)) << "the repaired source can restore the cover offline";
  }
#endif
  // Automatic requests use persisted per-install metadata, including after a
  // manual refresh. Local reconstruction must still work during this interval.
  sparxie::ArtRefreshOptions automatic;
  automatic.automatic = true;
  auto restarted = env_at(root);
  sparxie::refresh_official(restarted, get_url, decode);
  automatic.now = std::chrono::system_clock::now();
  const auto checked_at = automatic.now;
  const auto metadata_path = env.host_data / "art-metadata" / "genshin-cn.json";
  const auto last_check = [&]() {
    sparxie::json metadata;
    std::ifstream in(metadata_path);
    in >> metadata;
    return metadata.value("lastAttemptAt", std::int64_t { 0 });
  };
  const auto before_automatic = last_check();
  fs::remove(cover);
  sparxie::refresh_official(restarted, get_url, decode, {}, automatic);
  EXPECT_EQ(last_check(), before_automatic);
  EXPECT_TRUE(fs::exists(cover)) << "daily network throttling does not suppress local repair";
  automatic.now = checked_at + std::chrono::hours(25);
  const auto failed_get = [&](const std::string &) -> std::optional<std::string> {
    return std::nullopt;
  };
  sparxie::refresh_official(restarted, failed_get, decode, {}, automatic);
  EXPECT_EQ(last_check(), 0) << "a failed check must not start the daily interval";
  automatic.now += std::chrono::minutes(1);
  sparxie::refresh_official(restarted, get_url, decode, {}, automatic);
  EXPECT_GT(last_check(), before_automatic) << "a later visit retries a failed check";
  automatic.now += std::chrono::hours(25);
  const auto throwing_get = [&](const std::string &url) -> std::optional<std::string> {
    if (url.find("getGames?launcher_id=jGHBHlcOq1") != std::string::npos) throw std::runtime_error("network failure");
    return get_url(url);
  };
  EXPECT_THROW(sparxie::refresh_official(restarted, throwing_get, decode, {}, automatic), std::runtime_error);
  EXPECT_EQ(last_check(), 0);
  sparxie::refresh_official(restarted, get_url, decode, {}, automatic);
  EXPECT_GT(last_check(), 0) << "an interrupted check remains eligible for retry";
  const auto after_retry = last_check();
  sparxie::refresh_official(restarted, get_url, decode, {}, automatic);
  EXPECT_EQ(last_check(), after_retry) << "a successful retry starts the daily interval";
  automatic.now += std::chrono::minutes(1);
  automatic.automatic = false;
  sparxie::refresh_official(restarted, get_url, decode, {}, automatic);
  EXPECT_GT(last_check(), after_retry) << "manual checks bypass the daily interval";
  const auto after_manual = last_check();
  automatic.automatic = true;
  automatic.now += std::chrono::minutes(1);
  sparxie::refresh_official(restarted, get_url, decode, {}, automatic);
  EXPECT_EQ(last_check(), after_manual);
  {
    sparxie::json metadata;
    std::ifstream metadata_in(metadata_path);
    metadata_in >> metadata;
    EXPECT_EQ(metadata["files"][background.filename().string()]["sha256"].get<std::string>().size(), 64u);
  }
  {
    std::ofstream altered(background, std::ios::binary | std::ios::trunc);
    altered << "altered-but-decodable";
  }
  fs::remove(cover);
  sparxie::refresh_official(restarted, get_url, decode, {}, automatic);
  EXPECT_EQ(last_check(), after_manual);
  EXPECT_FALSE(fs::exists(cover)) << "a hash mismatch must not publish altered cached bytes, even if the decoder accepts them";
  automatic.automatic = false;
  sparxie::refresh_official(restarted, get_url, decode, {}, automatic);
  EXPECT_TRUE(fs::exists(cover));
  automatic.automatic = true;
  fs::remove(metadata_path);
  sparxie::refresh_official(restarted, get_url, decode, {}, automatic);
  EXPECT_GT(last_check(), 0) << "a missing per-install record is independent of other games";
  {
    std::ofstream invalid(metadata_path, std::ios::binary | std::ios::trunc);
    invalid << "not json";
  }
  sparxie::refresh_official(restarted, get_url, decode, {}, automatic);
  EXPECT_GT(last_check(), 0);
  const auto after_invalid = last_check();
  sparxie::refresh_official(restarted, get_url, decode, {}, automatic);
  EXPECT_EQ(last_check(), after_invalid) << "a malformed record is repaired instead of causing repeated queries";
  std::ifstream in(env.apps_file);
  sparxie::json after;
  in >> after;
  EXPECT_EQ(after["apps"][0]["sparxie"]["cover"], "custom");
  EXPECT_TRUE(after["apps"][0].value("image-path", std::string()).empty());
}

TEST(SparxieHost, StatusCarriesTheLaunchersNoteAndNothingWhenThereIsNone) {
  const fs::path root = fs::temp_directory_path() / "sparxie-launch-notice-test";
  fs::remove_all(root);
  fs::create_directories(root);
  sparxie::HostEnv env = env_at(root);
  EXPECT_TRUE(sparxie::component_status(env).body["launchNotice"].is_null());
  fs::create_directories(env.host_data);
  {
    std::ofstream out(env.host_data / "launch-notice.json", std::ios::binary);
    out << R"({"version":1,"id":"a1","time":"2026-11-11T12:00:00Z","kind":"direct","profile":"p1","game":"starRail","message":"Sparxie 未能接管本次启动，已直接启动游戏","messageEn":"Sparxie could not take over this launch; the game was started directly","reason":"x","log":""})";
  }
  const auto status = sparxie::component_status(env);
  ASSERT_TRUE(status.body["launchNotice"].is_object());
  EXPECT_EQ(status.body["launchNotice"]["kind"], "direct");
  EXPECT_EQ(status.body["launchNotice"]["message"], "Sparxie 未能接管本次启动，已直接启动游戏");
  EXPECT_EQ(sparxie::launch_notice(env)["id"], "a1");
  {
    std::ofstream out(env.host_data / "launch-notice.json", std::ios::binary | std::ios::trunc);
    out << "{ not json";
  }
  EXPECT_TRUE(sparxie::launch_notice(env).is_null());
  {
    std::ofstream out(env.host_data / "launch-notice.json", std::ios::binary | std::ios::trunc);
    out << R"({"version":1,"kind":"direct"})";
  }
  EXPECT_TRUE(sparxie::launch_notice(env).is_null());
  fs::remove_all(root);
}

namespace {
  std::uint32_t
  crc32_of(const std::string &data) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const unsigned char byte : data) {
      crc ^= byte;
      for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
  }

  void
  put32(std::string &out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>(value >> (8 * i) & 0xFF));
  }

  void
  put16(std::string &out, std::uint16_t value) {
    out.push_back(static_cast<char>(value & 0xFF));
    out.push_back(static_cast<char>(value >> 8));
  }

  // A zip with one stored entry (what NTE's launcher file list serves for its pictures, without the compression).
  std::string
  zip_of(const std::string &name, const std::string &data) {
    std::string out;
    const std::uint32_t crc = crc32_of(data);
    put32(out, 0x04034b50);
    put16(out, 20);
    put16(out, 0);
    put16(out, 0);
    put32(out, 0);
    put32(out, crc);
    put32(out, static_cast<std::uint32_t>(data.size()));
    put32(out, static_cast<std::uint32_t>(data.size()));
    put16(out, static_cast<std::uint16_t>(name.size()));
    put16(out, 0);
    out += name;
    out += data;
    const std::uint32_t central = static_cast<std::uint32_t>(out.size());
    put32(out, 0x02014b50);
    put16(out, 20);
    put16(out, 20);
    put16(out, 0);
    put16(out, 0);
    put32(out, 0);
    put32(out, crc);
    put32(out, static_cast<std::uint32_t>(data.size()));
    put32(out, static_cast<std::uint32_t>(data.size()));
    put16(out, static_cast<std::uint16_t>(name.size()));
    put16(out, 0);
    put16(out, 0);
    put16(out, 0);
    put16(out, 0);
    put32(out, 0);
    put32(out, 0);
    out += name;
    const std::uint32_t central_size = static_cast<std::uint32_t>(out.size()) - central;
    put32(out, 0x06054b50);
    put16(out, 0);
    put16(out, 0);
    put16(out, 1);
    put16(out, 1);
    put32(out, central_size);
    put32(out, central);
    put16(out, 0);
    return out;
  }

  // What the official sources answer in the vendor refresh tests. `webp` pictures are the bytes the test decoder cannot read (a machine without the WebP codec).
  struct VendorNet {
    bool kuro_up = true;
    bool hypergryph_up = true;
    bool steam_up = true;
    bool pics_up = true;
    bool icons_up = true;
    int icon_side = 256;
    int icon_fetches = 0;
    bool nte_up = true;
    int pictures = 0;
    std::vector<std::string> picture_urls;

    std::optional<std::string>
    get(const std::string &url) {
      if (url.find("getGames") != std::string::npos) {
        sparxie::json body;
        body["data"]["games"][0]["biz"] = "hk4e_cn";
        body["data"]["games"][0]["display"]["background"]["url"] = "https://cdn/posterHASH.webp";
        return body.dump();
      }
      if (url.find("kurogame.com/launcher/launcher/") != std::string::npos && url.find("index.json") != std::string::npos)
        return kuro_up ? std::optional<std::string>("{\"functionCode\":{\"background\":\"KuroBackgroundCode\"}}") : std::nullopt;
      if (url.find("/background/KuroBackgroundCode/") != std::string::npos)
        return kuro_up ? std::optional<std::string>("{\"functionSwitch\":1,\"firstFrameImage\":\"https://pcdownload-huoshan.aki-game.com/launcher/clientUpload/z9eh4ixe3jlnk7wx8a.webp\",\"slogan\":\"https://pcdownload-huoshan.aki-game.com/launcher/clientUpload/sh81q4z9f428xrpo8d.png\"}") : std::nullopt;
      if (url.find("IStoreBrowseService") != std::string::npos) {
        if (!steam_up) return std::nullopt;
        const auto at = url.find("%22appid%22%3A");
        const std::string id = at == std::string::npos ? "3513350" : url.substr(at + 14, url.find_first_not_of("0123456789", at + 14) - at - 14);
        return "{\"response\":{\"store_items\":[{\"appid\":" + id + ",\"assets\":{\"asset_url_format\":\"steam/apps/" + id + "/${FILENAME}?t=1\","
               "\"library_capsule_2x\":\"07948a96389614937d331335b9dca86bd5166d7c/library_capsule_2x.jpg\",\"community_icon\":\"b2065aa2\","
               "\"raw_page_background\":\"7c80b6040bdbd6d48471c33dbc55e7fbca8abc3" + id.substr(0, 1) + "/page_bg_raw.jpg\"}}]}}";
      }
      if (url.rfind("https://api.steamcmd.net/v1/info/", 0) == 0) {
        if (!pics_up) return std::nullopt;
        const std::string id = url.substr(33);
        return "{\"data\":{\"" + id + "\":{\"common\":{\"clienticon\":\"b2065aa2b618ff4b310e929024baf237a3d58ff9\",\"library_assets_full\":{"
               "\"library_capsule\":{\"image2x\":{\"english\":\"07948a96389614937d331335b9dca86bd5166d7c/library_capsule_2x.jpg\",\"schinese\":\"fcb169eb2c41ba8fa4e7a78d40ea57b7a635df03/library_capsule_schinese_2x.jpg\"}},"
               "\"library_hero\":{\"image\":{\"english\":\"71dc6e3d1b733e31187f06c547576c9916f10bdb/library_hero.jpg\"}},"
               "\"library_logo\":{\"image\":{\"english\":\"42099b9aa260f177b764231cf8d8d9ce69f03361/logo.png\",\"schinese\":\"8555af917c101826af81713c250cc74a929a00d8/logo_schinese.png\"}}}}}}}";
      }
      // the program icon files: Steam's .ico (a 256 px PNG entry beside small bitmaps) and the Yostar site's PNG
      if (url == "https://ak.hypergryph.com/") return std::string("<html><defs><path id=\"svg_def-title_arknights\" fill-rule=\"evenodd\" fill=\"currentColor\" d=\"M20 20h200v60H20zM40 40h160v20H40z\"/></defs></html>");
      if (url.find(".ico") != std::string::npos) {
        ++icon_fetches;
        return icons_up ? std::optional<std::string>(pefix::ico_file({ pefix::dib_image(32, 20), pefix::png_image(icon_side, 60) })) : std::nullopt;
      }
      if (url.find("yo-star.com") != std::string::npos) {
        ++icon_fetches;
        if (!icons_up) return std::nullopt;
        const auto png = sparxie::encode_png(pefix::picture(icon_side / 2, 90));
        return std::string(png.begin(), png.end());
      }
      if (url.find("getAllGameBasicInfo") != std::string::npos) return std::string("{}");
      if (url.find("Version.ini") != std::string::npos) return nte_up ? std::optional<std::string>("FileListURL=https://yhcdn1.wmupd.com/hd/publish_ob/launcher/1/AllFiles.xml\r\n") : std::nullopt;
      if (url.find("AllFiles.xml") != std::string::npos)
        return "<Url BaseUrl=\"https://yhcdn1.wmupd.com/hd/publish_ob/launcher\" /><ProductVersion Version=\"1\" /><File Checksum=\"cf54a64e41f1435e162948f77e768b67\" Path=\"/ResFilesM/1289/bgimgs/bg_0.png\" />";
      if (url == "https://yh.wanmei.com/") return "<img src=\"https://yh.wanmei.com/images/cover261105/logo.png\">";
      if (url.find("bg_0.png.zip") != std::string::npos) return zip_of("bg_0.png", "png-bytes");
      if (url.find("version_briefing") != std::string::npos)
        return "<link href=\"https://web.hycdn.cn/endfield/webview/_version_briefing/v1d6/favicon.ico\" rel=\"icon\"><script defer src=\"https://web.hycdn.cn/endfield/webview/_version_briefing/v1d6/version-v1d6.1d6d24.js\"></script>";
      ++pictures;
      picture_urls.push_back(url);
      // the launcher pictures of Hypergryph and Kuro are webp: the test decoder reads only "img" and "png-bytes"
      if (url.find(".webp") != std::string::npos) return std::string("WEBP");
      return std::string("img");
    }

    std::optional<std::string>
    post(const std::string &url, const std::string &body) {
      if (!hypergryph_up || url.find("batch_proxy") == std::string::npos) return std::nullopt;
      const std::string code = body.find("GzD1CpaWgmSq1wew") != std::string::npos ? "GzD1CpaWgmSq1wew" : "6LL0KJuqHBVz33WK";
      const bool arknights = code == "GzD1CpaWgmSq1wew";
      const std::string file = arknights ? "53a2be88a3371a1473ecd41e89fb0ad5.png" : "15d43bac17c83b83d53f667aeb639952.webp";
      return "{\"proxy_rsps\":[{\"kind\":\"get_main_bg_image\",\"get_main_bg_image_rsp\":{\"main_bg_image\":{\"url\":\"https://hg-utils-public.hycdn.cn/hg-utils/prod/eppcsuwqpaueijqk/" + code + "/15/d4/" + file + "\"}}}]}";
    }
  };

  sparxie::Rgba
  decode_test_picture(std::string_view bytes) {
    if (bytes == "img" || bytes == "png-bytes") return textured(16, 16, 100, 110, 130);
    if (bytes.size() > 8 && bytes.compare(0, 4, "\x89PNG") == 0) return sparxie::decode_image(reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size());
    return {};
  }

  fs::path
  cover_of(const sparxie::HostEnv &env, const std::string &id) {
    std::error_code ec;
    for (const auto &entry : fs::directory_iterator(env.covers_dir, ec))
      if (entry.path().filename().string().rfind("sparxie-" + id + "-", 0) == 0) return entry.path();
    return fs::path {};
  }

  sparxie::HostEnv
  vendor_env(const char *name) {
    const fs::path root = fs::temp_directory_path() / name;
    fs::remove_all(root);
    sparxie::HostEnv env = env_at(root);
    fs::create_directories(root);
    std::ofstream out(env.apps_file);
    out << sparxie::json { { "apps", sparxie::json::array() } }.dump();
    return env;
  }

  bool
  has_published(const sparxie::HostEnv &env, const std::string &id) {
    const fs::path posters = env.host_data / "posters" / id;
    return !cover_of(env, id).empty() && fs::is_regular_file(posters / "banner.png") && fs::is_regular_file(posters / "hero.jpg") && fs::is_regular_file(posters / "icon.png");
  }
}  // namespace

TEST(Host, RefreshPublishesEveryTitleThroughOnePathWithItsOfficialSources) {
  sparxie::HostEnv env = vendor_env("sparxie-host-refresh-vendor");
  VendorNet net;
  auto get_url = [&](const std::string &url) { return net.get(url); };
  auto post_url = [&](const std::string &url, const std::string &body) { return net.post(url, body); };
  const auto first = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  ASSERT_TRUE(first.status.ok) << first.body.dump();
  const sparxie::json &sources = first.body["sources"];
  // Endfield cn/bilibili: the launcher's picture has the title painted in, so the clean variant (Steam's library hero + logo) is taken first.
  EXPECT_EQ(sources["endfield-cn"], "steam-clean") << first.body.dump();
  EXPECT_EQ(sources["endfield-bili"], "steam-clean");
  EXPECT_EQ(sources["endfield-global"], "steam");
  // Arknights cn: the launcher's png decodes.
  EXPECT_EQ(sources["arknights-cn"], "hypergryph");
  EXPECT_NE(cover_of(env, "arknights-cn").filename().string().find("53a2be88a3371a1473ecd41e89fb0ad5"), std::string::npos) << cover_of(env, "arknights-cn");
  // Kuro: its first frame is a webp too; the national builds have no second source and get the placeholder, the global builds the store.
  EXPECT_EQ(sources["wuwa-cn"], "placeholder");
  EXPECT_EQ(sources["wuwa-global"], "steam");
  EXPECT_EQ(sources["pgr-cn"], "placeholder");
  EXPECT_EQ(sources["pgr-global"], "steam");
  // NTE: the national launcher's zipped png, the store build globally.
  EXPECT_EQ(sources["nte-cn"], "nte-launcher");
  EXPECT_EQ(sources["nte-global"], "steam");
  EXPECT_NE(cover_of(env, "nte-cn").filename().string().find("cf54a64e41f1435e162948f77e768b67"), std::string::npos);
  // Arknights global has no sourced official art at all: the placeholder, not counted as a failure.
  EXPECT_EQ(sources["arknights-global"], "placeholder");
  for (const auto &id : first.body["skipped"]) EXPECT_NE(id.get<std::string>(), "arknights-global");
  // Every title and region is published the same way: portrait cover, banner, landscape hero and icon.
  for (const char *vendor : { "endfield", "arknights", "wuwa", "pgr", "nte" })
    for (const char *region : { "cn", "bili", "global" }) {
      const std::string id = std::string(vendor) + "-" + region;
      if (std::string(vendor) == "arknights" && std::string(region) == "bili") continue;
      if (std::string(vendor) == "pgr" && std::string(region) == "bili") continue;
      EXPECT_TRUE(has_published(env, id)) << id;
    }
  // the placeholder's own landscape card is the hero, and a store build's finished capsule the cover
  EXPECT_NE(cover_of(env, "wuwa-cn").filename().string().find("placeholder"), std::string::npos);
  EXPECT_EQ(sparxie::json::parse(std::ifstream(env.host_data / "posters" / "wuwa-cn" / "index.json"))["version"], "placeholder");
  // Every title and region has a real icon of 256 px (Steam's client icon, or Yostar's site icon for Arknights), never a crop of the background.
  for (const char *id : { "endfield-cn", "endfield-bili", "endfield-global", "wuwa-cn", "wuwa-bili", "wuwa-global", "pgr-cn", "pgr-global", "nte-cn", "nte-bili", "nte-global" })
    EXPECT_EQ(first.body["icons"][id], "steam-clienticon") << id;
  for (const char *id : { "arknights-cn", "arknights-global" }) EXPECT_EQ(first.body["icons"][id], "official-site") << id;
  for (const char *id : { "endfield-cn", "wuwa-global", "nte-cn", "arknights-global" }) {
    std::ifstream in(env.host_data / "posters" / id / "icon.png", std::ios::binary);
    const std::string png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const sparxie::Rgba icon = sparxie::decode_image(reinterpret_cast<const std::uint8_t *>(png.data()), png.size());
    EXPECT_EQ(icon.w, 256) << id;
    EXPECT_EQ(icon.h, 256) << id;
  }
  EXPECT_EQ(sparxie::json::parse(std::ifstream(env.host_data / "posters" / "endfield-cn" / "index.json"))["iconSource"], "steam-clienticon");
  // the clean variant's logo and finished capsule are kept for the hero and the cover (the Chinese logo for the national client)
  EXPECT_TRUE(fs::is_regular_file(env.host_data / "posters" / "endfield-cn" / "71dc6e3d1b73-8555af917c10-logo.bin"));
  EXPECT_TRUE(fs::is_regular_file(env.host_data / "posters" / "endfield-global" / "7c80b6040bdbd6d4-07948a963896-42099b9aa260-logo.bin"));
  // A second run changes nothing: the versions answer again, nothing is written twice and no icon is fetched again.
  net.icon_fetches = 0;
  const auto second = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  EXPECT_EQ(second.body["updated"], 0) << second.body.dump();
  EXPECT_EQ(net.icon_fetches, 0) << "a real icon made earlier stays";
}

TEST(Host, RefreshTakesTheLauncherPictureWhenItDecodesAndKuroItsFirstFrame) {
  sparxie::HostEnv env = vendor_env("sparxie-host-refresh-launcher");
  VendorNet net;
  auto get_url = [&](const std::string &url) { return net.get(url); };
  auto post_url = [&](const std::string &url, const std::string &body) { return net.post(url, body); };
  // a machine whose decoder reads webp
  const auto decode = [](std::string_view bytes) { return bytes == "WEBP" || bytes == "img" || bytes == "png-bytes" ? textured(16, 16, 100, 110, 130) : sparxie::Rgba {}; };
  const auto first = sparxie::refresh_official(env, get_url, decode, post_url);
  ASSERT_TRUE(first.status.ok) << first.body.dump();
  // the clean variant leads even on a machine that decodes the launcher's webp: no title painted twice
  EXPECT_EQ(first.body["sources"]["endfield-cn"], "steam-clean");
  EXPECT_NE(cover_of(env, "endfield-cn").filename().string().find("71dc6e3d1b73-8555af917c10"), std::string::npos) << cover_of(env, "endfield-cn");
  EXPECT_EQ(first.body["sources"]["wuwa-cn"], "kuro");
  EXPECT_EQ(first.body["sources"]["wuwa-global"], "kuro");
  EXPECT_EQ(first.body["sources"]["pgr-cn"], "kuro");
  EXPECT_NE(cover_of(env, "wuwa-cn").filename().string().find("z9eh4ixe3jlnk7wx8a-8555af917c10"), std::string::npos) << cover_of(env, "wuwa-cn");
  for (const char *id : { "endfield-cn", "endfield-bili", "wuwa-cn", "wuwa-global", "pgr-cn", "pgr-global", "arknights-cn", "nte-cn" }) EXPECT_TRUE(has_published(env, id)) << id;
  // the key art and the wordmark are kept for the hero
  EXPECT_TRUE(fs::is_regular_file(env.host_data / "posters" / "wuwa-cn" / "z9eh4ixe3jlnk7wx8a-8555af917c10-background.bin"));
  EXPECT_TRUE(fs::is_regular_file(env.host_data / "posters" / "wuwa-cn" / "z9eh4ixe3jlnk7wx8a-8555af917c10-logo.bin"));
  // the hero of every title comes from its cached key art on the next run without fetching a picture again
  fs::remove(env.host_data / "posters" / "wuwa-cn" / "hero.jpg");
  net.pictures = 0;
  const auto second = sparxie::refresh_official(env, get_url, decode, post_url);
  EXPECT_EQ(second.body["updated"], 0) << second.body.dump();
  EXPECT_EQ(second.body["heroes"], 1);
  EXPECT_EQ(net.pictures, 0) << (net.picture_urls.empty() ? std::string() : net.picture_urls.front());
  EXPECT_TRUE(fs::is_regular_file(env.host_data / "posters" / "wuwa-cn" / "hero.jpg"));
}

TEST(Host, ARealPictureIsNeverReplacedByThePlaceholderWhenTheSourcesAreDown) {
  sparxie::HostEnv env = vendor_env("sparxie-host-refresh-offline");
  VendorNet net;
  auto get_url = [&](const std::string &url) { return net.get(url); };
  auto post_url = [&](const std::string &url, const std::string &body) { return net.post(url, body); };
  const auto first = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  ASSERT_TRUE(first.status.ok);
  const fs::path before = cover_of(env, "arknights-cn");
  ASSERT_FALSE(before.empty());
  net.hypergryph_up = false;
  net.kuro_up = false;
  net.steam_up = false;
  net.nte_up = false;
  net.pics_up = false;
  net.icons_up = false;
  const auto second = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  EXPECT_EQ(second.body["updated"], 0) << second.body.dump();
  // the real icon made earlier stays when the icon sources are down too
  EXPECT_EQ(sparxie::json::parse(std::ifstream(env.host_data / "posters" / "arknights-cn" / "index.json"))["iconSource"], "official-site");
  EXPECT_TRUE(fs::is_regular_file(env.host_data / "posters" / "arknights-cn" / "icon.png"));
  EXPECT_EQ(cover_of(env, "arknights-cn"), before);
  EXPECT_NE(cover_of(env, "arknights-cn").filename().string().find("53a2be88a3371a1473ecd41e89fb0ad5"), std::string::npos);
  EXPECT_EQ(sparxie::json::parse(std::ifstream(env.host_data / "posters" / "nte-cn" / "index.json"))["version"], "cf54a64e41f1435e162948f77e768b67");
  // a title that never had a real picture stays on its placeholder, and is reported as unanswered
  bool listed = false;
  for (const auto &id : second.body["skipped"]) listed = listed || id.get<std::string>() == "arknights-cn";
  EXPECT_TRUE(listed) << second.body.dump();
}

TEST(Host, APictureThatIsTooLargeOrABrokenZipFallsToThePlaceholder) {
  sparxie::HostEnv env = vendor_env("sparxie-host-refresh-bounds");
  VendorNet net;
  auto get_url = [&](const std::string &url) -> std::optional<std::string> {
    // the national NTE launcher answers a zip that is no zip and a store that answers a picture of 30 MiB
    if (url.find("bg_0.png.zip") != std::string::npos) return std::string("not a zip at all");
    if (url.find("page_bg_raw") != std::string::npos) return std::string(30u * 1024u * 1024u, 'x');
    return net.get(url);
  };
  auto post_url = [&](const std::string &url, const std::string &body) { return net.post(url, body); };
  const auto first = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  ASSERT_TRUE(first.status.ok);
  EXPECT_EQ(first.body["sources"]["nte-cn"], "placeholder") << first.body.dump();
  EXPECT_EQ(first.body["sources"]["nte-global"], "placeholder");
  EXPECT_TRUE(has_published(env, "nte-cn"));
  EXPECT_TRUE(has_published(env, "nte-global"));
}

TEST(Host, ABlankDecodeIsAFailedDecodeForEveryTitleAndABlankHeroIsHealedForEveryTitle) {
  sparxie::HostEnv env = vendor_env("sparxie-host-refresh-blank");
  VendorNet net;
  auto get_url = [&](const std::string &url) { return net.get(url); };
  auto post_url = [&](const std::string &url, const std::string &body) { return net.post(url, body); };
  // a decoder that answers one colour for every picture: no title publishes it; each falls to its placeholder
  const auto zeros = [](std::string_view) { return solid(16, 16, 0, 0, 0); };
  const auto blank_run = sparxie::refresh_official(env, get_url, zeros, post_url);
  ASSERT_TRUE(blank_run.status.ok) << blank_run.body.dump();
  for (const char *id : { "endfield-cn", "wuwa-cn", "nte-global", "arknights-cn" }) EXPECT_EQ(blank_run.body["sources"][id], "placeholder") << id;
  EXPECT_FALSE(fs::is_regular_file(env.host_data / "posters" / "wuwa-cn" / "z9eh4ixe3jlnk7wx8a-8555af917c10-background.bin")) << "a blank picture is not cached";
  // a good decoder replaces the placeholders; then a blank hero of a non-HoYoverse title is composed again from its cached art
  const auto good = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  ASSERT_TRUE(good.status.ok);
  EXPECT_EQ(good.body["sources"]["arknights-cn"], "hypergryph");
  const fs::path hero = env.host_data / "posters" / "arknights-cn" / "hero.jpg";
  const auto blank_jpeg = sparxie::encode_jpeg(solid(64, 36, 0, 0, 0), 90);
  {
    std::ofstream out(hero, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(blank_jpeg.data()), static_cast<std::streamsize>(blank_jpeg.size()));
  }
  ASSERT_TRUE(sparxie::jpeg_is_blank(std::string_view(reinterpret_cast<const char *>(blank_jpeg.data()), blank_jpeg.size())));
  const auto healed = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  EXPECT_GE(healed.body["heroes"].get<int>(), 1) << healed.body.dump();
  std::ifstream in(hero, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  EXPECT_FALSE(sparxie::jpeg_is_blank(bytes));
}

namespace {
  // a Genshin install (bili marker) and a Sparxie component beside the host
  sparxie::HostEnv
  kbm_env(const fs::path &root) {
    fs::remove_all(root);
    fs::create_directories(root / "game" / "YuanShen_Data" / "Plugins");
    std::ofstream(root / "game" / "YuanShen.exe") << "x";
    std::ofstream(root / "game" / "YuanShen_Data" / "Plugins" / "PCGameSDK.dll") << "x";
    sparxie::HostEnv env = env_at(root);
    const fs::path component = root / "install" / "components" / "sparxie";
    fs::create_directories(component / "app-0.1.0-test");
    std::ofstream(component / "Sparxie.exe") << "x";
    std::ofstream(component / "version.ini") << "exe_path=app-0.1.0-test\\Sparxie.Desktop.exe\n";
    env.process_running = [](const std::vector<std::string> &) { return false; };
    return env;
  }
}  // namespace
TEST(Host, SparxieServesKeyboardMouseAndGamepadThroughItself) {
  const fs::path root = fs::temp_directory_path() / "sparxie-host-kbm-switch";
  sparxie::HostEnv env = kbm_env(root);
  const auto status = sparxie::component_status(env);
  auto kbm = sparxie::create_app(env, { { "path", (root / "game" / "YuanShen.exe").string() }, { "mode", "touch" }, { "name", "Genshin pad" }, { "options", { { "input", "kbm" }, { "fpsUnlock", true }, { "fps", 144 } } } });
  ASSERT_TRUE(kbm.status.ok) << kbm.status.error;
  // still a Sparxie launch (the launcher), with the profile saying: no touch interface
  EXPECT_EQ(kbm.body["app"]["sparxie"]["mode"], "touch");
  EXPECT_NE(kbm.body["app"]["cmd"].get<std::string>().find("--profile"), std::string::npos);
  EXPECT_EQ(kbm.body["app"]["sparxie"]["options"]["input"], "kbm");
  const auto stored = sparxie::read_store(env.data_dir);
  ASSERT_TRUE(stored.status.ok);
  EXPECT_EQ(stored.document["profiles"][0]["disableTouchUi"], true);
  EXPECT_EQ(stored.document["profiles"][0]["hoyo"]["fpsUnlockEnabled"], true);
  // the same title with touch: the profile has the touch interface (disableTouchUi omitted)
  auto touch = sparxie::create_app(env, { { "path", (root / "game" / "YuanShen.exe").string() }, { "mode", "touch" }, { "name", "Genshin touch" }, { "options", { { "input", "touch" } } } });
  ASSERT_TRUE(touch.status.ok) << touch.status.error;
  EXPECT_FALSE(sparxie::read_store(env.data_dir).document["profiles"][1].contains("disableTouchUi"));
  // editing the pad application back to touch turns the interface on in its own profile and leaves the other one alone
  sparxie::json apps;
  {
    std::ifstream in(env.apps_file);
    in >> apps;
  }
  const int pad_index = apps["apps"][0].value("name", std::string()) == "Genshin pad" ? 0 : 1;
  auto edit = sparxie::update_app(env, pad_index, { { "options", { { "input", "touch" }, { "fpsUnlock", true }, { "fps", 144 } } } });
  ASSERT_TRUE(edit.status.ok) << edit.status.error;
  const auto after = sparxie::read_store(env.data_dir);
  EXPECT_FALSE(after.document["profiles"][0].contains("disableTouchUi"));
  EXPECT_FALSE(after.document["profiles"][1].contains("disableTouchUi"));
}
TEST(Host, ALaunchBringsAnOlderKeyboardMouseProfileInLineWithTheApplication) {
  const fs::path root = fs::temp_directory_path() / "sparxie-host-kbm-launch";
  sparxie::HostEnv env = kbm_env(root);
  auto made = sparxie::create_app(env, { { "path", (root / "game" / "YuanShen.exe").string() }, { "mode", "touch" }, { "name", "Genshin pad" }, { "options", { { "input", "kbm" }, { "fpsUnlock", true }, { "fps", 120 } } } });
  ASSERT_TRUE(made.status.ok) << made.status.error;
  const std::string cmd = made.body["app"]["cmd"];
  // an application made before the switch existed: its profile has no disableTouchUi (Sparxie reads that as the touch interface)
  sparxie::json doc = sparxie::read_store(env.data_dir).document;
  doc["profiles"][0].erase("disableTouchUi");
  {
    std::ofstream out(env.data_dir / "config.json");
    out << doc.dump(2);
  }
  // Sparxie open: nothing is written
  env.process_running = [](const std::vector<std::string> &names) { return std::find(names.begin(), names.end(), "Sparxie.exe") != names.end(); };
  EXPECT_TRUE(sparxie::prepare_launch(env, "Genshin pad", cmd).ok);
  EXPECT_FALSE(sparxie::read_store(env.data_dir).document["profiles"][0].contains("disableTouchUi"));
  // Sparxie closed: the profile says no touch interface, and nothing else in it changed
  env.process_running = [](const std::vector<std::string> &) { return false; };
  EXPECT_TRUE(sparxie::prepare_launch(env, "Genshin pad", cmd).ok);
  const auto after = sparxie::read_store(env.data_dir).document;
  EXPECT_EQ(after["profiles"][0]["disableTouchUi"], true);
  EXPECT_EQ(after["profiles"][0]["hoyo"]["targetFps"], 120);
  EXPECT_EQ(after["profiles"].size(), 1u);
}

// ---- applications of the first builds (no stored input) ----
namespace {
  sparxie::json
  read_apps(const fs::path &file) {
    std::ifstream in(file);
    sparxie::json body;
    in >> body;
    return body;
  }
}  // namespace
TEST(AppsOfTheFirstBuilds, ADirectLaunchIsKeyboardMouseAndGamepadAndGoesThroughASparxieThatCanKeepThePcInterface) {
  const fs::path root = fs::temp_directory_path() / "sparxie-pc-legacy";
  sparxie::HostEnv env = kbm_env(root);
  fs::create_directories(env.install_root / "tools");
  std::ofstream(env.install_root / "tools" / "sparxie-launch.exe") << "x";
  // made as a direct launch, with options but no input (the first builds)
  auto made = sparxie::create_app(env, { { "path", (root / "game" / "YuanShen.exe").string() }, { "mode", "pc" }, { "name", "Genshin direct" }, { "options", { { "fpsUnlock", true }, { "fps", 144 }, { "input", "touch" } } } });
  ASSERT_TRUE(made.status.ok) << made.status.error;
  {
    auto apps = read_apps(env.apps_file);
    ASSERT_EQ(apps["apps"][0]["sparxie"]["mode"], "pc");
    apps["apps"][0]["sparxie"]["options"].erase("input");
    std::ofstream(env.apps_file) << apps.dump();
  }
  // Sparxie open: nothing is written, the application waits for the next start
  env.process_running = [](const std::vector<std::string> &names) { return std::find(names.begin(), names.end(), "Sparxie.exe") != names.end(); };
  sparxie::attach_official_covers(env);
  EXPECT_EQ(read_apps(env.apps_file)["apps"][0]["sparxie"]["mode"], "pc");
  env.process_running = [](const std::vector<std::string> &) { return false; };
  EXPECT_GT(sparxie::attach_official_covers(env), 0);
  const auto app = read_apps(env.apps_file)["apps"][0];
  EXPECT_EQ(app["sparxie"]["mode"], "touch");
  EXPECT_FALSE(app["sparxie"]["profile"].get<std::string>().empty());
  EXPECT_EQ(app["sparxie"]["options"]["input"], "kbm") << "the input it always had is stored";
  EXPECT_EQ(app["sparxie"]["options"]["fpsUnlock"], true) << "its Sparxie options are kept";
  EXPECT_EQ(app["sparxie"]["options"]["fps"], 144);
  EXPECT_NE(app["cmd"].get<std::string>().find("sparxie-launch"), std::string::npos) << app["cmd"];
  EXPECT_EQ(app["elevated"], true);
  const auto store = sparxie::read_store(env.data_dir).document;
  ASSERT_EQ(store["profiles"].size(), 1u);
  EXPECT_EQ(store["profiles"][0]["disableTouchUi"], true) << "a session with the PC interface";
  EXPECT_EQ(store["profiles"][0]["hoyo"]["fpsUnlockEnabled"], true);
  EXPECT_EQ(sparxie::attach_official_covers(env), 0) << "the next start changes nothing";
}

TEST(AppsOfTheFirstBuilds, ZenlessZoneZeroKeyboardMouseAndGamepadUsesNothingOfSparxieAndStartsDirectly) {
  const fs::path root = fs::temp_directory_path() / "sparxie-zzz-kbm";
  sparxie::HostEnv env = kbm_env(root);
  fs::create_directories(root / "zzz");
  std::ofstream(root / "zzz" / "ZenlessZoneZero.exe") << "x";
  auto made = sparxie::create_app(env, { { "path", (root / "zzz" / "ZenlessZoneZero.exe").string() }, { "region", "cn" }, { "mode", "touch" }, { "name", "ZZZ pad" }, { "options", { { "input", "kbm" } } } });
  ASSERT_TRUE(made.status.ok) << made.status.error;
  EXPECT_EQ(made.body["app"]["sparxie"]["mode"], "pc") << "Zenless Zone Zero has no unlock: keyboard and mouse asks nothing of Sparxie";
  EXPECT_EQ(made.body["app"]["cmd"].get<std::string>().find("sparxie-launch"), std::string::npos);
  EXPECT_EQ(made.body["app"]["sparxie"]["options"]["input"], "kbm");
  EXPECT_FALSE(fs::exists(env.data_dir / "config.json")) << "no Sparxie profile for it";
  auto touch = sparxie::create_app(env, { { "path", (root / "zzz" / "ZenlessZoneZero.exe").string() }, { "region", "cn" }, { "mode", "touch" }, { "name", "ZZZ touch" }, { "options", { { "input", "touch" } } } });
  ASSERT_TRUE(touch.status.ok) << touch.status.error;
  EXPECT_EQ(touch.body["app"]["sparxie"]["mode"], "touch");
  EXPECT_FALSE(sparxie::read_store(env.data_dir).document["profiles"][0].contains("disableTouchUi"));
}

TEST(Store, AnEndfieldProfileIsAcceptedAndItsResolutionRoundTrips) {
  const fs::path root = fs::temp_directory_path() / "sparxie-endfield-profile";
  fs::remove_all(root);
  fs::create_directories(root / "data");
  sparxie::ProfileDraft draft;
  draft.game = "endfield";
  draft.display_name = "终末地";
  draft.executable = (root / "Endfield.exe").string();
  draft.id = "endfield-cn-1";
  draft.options = { { "input", "touch" }, { "fps", 165 }, { "fpsUnlock", true }, { "resolution", "1920×1080" } };
  draft.display_fps = 144;
  const auto stored = sparxie::add_profile(root / "data", draft, {});
  ASSERT_TRUE(stored.status.ok) << stored.status.error;
  const auto doc = sparxie::read_store(root / "data").document;
  ASSERT_EQ(doc["profiles"].size(), 1u);
  EXPECT_EQ(doc["profiles"][0]["game"], "endfield");
  const auto &hoyo = doc["profiles"][0]["hoyo"];
  EXPECT_EQ(hoyo["endfieldInputMode"], "touch");
  EXPECT_EQ(hoyo["endfieldAutoResolution"], false);
  EXPECT_EQ(hoyo["endfieldWidth"], 1920);
  EXPECT_EQ(hoyo["endfieldHeight"], 1080);
  const auto options = sparxie::options_from_hoyo(hoyo);
  EXPECT_EQ(options["input"], "touch");
  EXPECT_EQ(options["resolution"], "1920×1080");
  // the removed automatic input: a profile of an older build that still says it reads as touch, and a draft that still says it is written as touch
  EXPECT_EQ(sparxie::options_from_hoyo({ { "endfieldInputMode", "auto" } })["input"], "touch");
  EXPECT_EQ(sparxie::options_from_hoyo({ { "endfieldInputMode", "pc" } })["input"], "kbm");
  sparxie::json old_options = { { "input", "auto" } };
  ASSERT_TRUE(sparxie::normalize_options(old_options).ok);
  EXPECT_EQ(old_options["input"], "touch");
  sparxie::json refused = { { "input", "nonsense" } };
  EXPECT_FALSE(sparxie::normalize_options(refused).ok);
  draft.options["resolution"] = "auto";
  ASSERT_TRUE(sparxie::update_profile(root / "data", "endfield-cn-1", draft, {}).status.ok);
  EXPECT_EQ(sparxie::read_store(root / "data").document["profiles"][0]["hoyo"]["endfieldAutoResolution"], true);
  EXPECT_FALSE(sparxie::options_from_hoyo(sparxie::read_store(root / "data").document["profiles"][0]["hoyo"]).contains("resolution"));
}

namespace {
  // A fake Hypergryph launcher folder with Endfield installed: <root>/games/Arknights Endfield/Endfield.exe, an executable whose icon is a 256 px PNG of a known colour.
  void
  install_fake_endfield(sparxie::HostEnv &env, const fs::path &root, std::uint8_t colour) {
    const fs::path game = root / "launcher" / "games" / "Arknights Endfield";
    fs::create_directories(game);
    const std::string exe = pefix::exe_file({ pefix::dib_image(32, 10), pefix::png_image(256, colour) });
    std::ofstream out(game / "Endfield.exe", std::ios::binary);
    out.write(exe.data(), static_cast<std::streamsize>(exe.size()));
    // the launcher's own SDK record names the national build, so the install is identified as endfield-cn
    fs::create_directories(game / "sdkdata");
    std::ofstream(game / "sdkdata" / "sdk_hgsdk_config.json") << "{}";
    env.hypergryph_roots = { root / "launcher" };
    env.steam_root = root / "no-steam";
    env.epic_manifests = root / "no-epic";
    env.uninstall_locations = [](const std::vector<std::string> &) { return std::vector<fs::path> {}; };
  }

  sparxie::Rgba
  icon_png_of(const sparxie::HostEnv &env, const std::string &id) {
    std::ifstream in(env.host_data / "posters" / id / "icon.png", std::ios::binary);
    const std::string png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return sparxie::decode_image(reinterpret_cast<const std::uint8_t *>(png.data()), png.size());
  }
}  // namespace

TEST(Host, TheIconOfAnInstalledTitleIsItsOwnProgramIcon) {
  sparxie::HostEnv env = vendor_env("sparxie-host-refresh-exe-icon");
  const fs::path root = fs::temp_directory_path() / "sparxie-host-refresh-exe-icon";
  install_fake_endfield(env, root, 90);
  VendorNet net;
  auto get_url = [&](const std::string &url) { return net.get(url); };
  auto post_url = [&](const std::string &url, const std::string &body) { return net.post(url, body); };
  const auto first = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  ASSERT_TRUE(first.status.ok) << first.body.dump();
  // the detected install's own executable wins over every download: its 256 px PNG entry, stored as it is
  EXPECT_EQ(first.body["icons"]["endfield-cn"], "exe") << first.body.dump();
  const sparxie::Rgba icon = icon_png_of(env, "endfield-cn");
  ASSERT_EQ(icon.w, 256);
  ASSERT_EQ(icon.h, 256);
  EXPECT_EQ(icon.px[0], 90);
  EXPECT_EQ(icon.px[1], 200);
  // the regions that are not installed take the store's client icon
  EXPECT_EQ(first.body["icons"]["endfield-global"], "steam-clienticon");
  EXPECT_EQ(icon_png_of(env, "endfield-global").px[0], 60);
  // a second run keeps it, and the cache says how it was made
  const auto second = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  EXPECT_EQ(second.body["icons"]["endfield-cn"], "exe");
  EXPECT_EQ(sparxie::json::parse(std::ifstream(env.host_data / "posters" / "endfield-cn" / "index.json"))["iconSource"], "exe");
}

TEST(Host, WithoutADownloadTheSiblingRegionsProgramIconThenAMonogramNeverACropOfTheCover) {
  sparxie::HostEnv env = vendor_env("sparxie-host-refresh-icon-fallback");
  const fs::path root = fs::temp_directory_path() / "sparxie-host-refresh-icon-fallback";
  install_fake_endfield(env, root, 120);
  VendorNet net;
  net.icons_up = false;
  net.pics_up = false;
  auto get_url = [&](const std::string &url) { return net.get(url); };
  auto post_url = [&](const std::string &url, const std::string &body) { return net.post(url, body); };
  const auto first = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  ASSERT_TRUE(first.status.ok) << first.body.dump();
  EXPECT_EQ(first.body["icons"]["endfield-cn"], "exe");
  EXPECT_EQ(first.body["icons"]["endfield-bili"], "exe-sibling");
  EXPECT_EQ(icon_png_of(env, "endfield-bili").px[0], 120);
  EXPECT_EQ(first.body["icons"]["wuwa-cn"], "monogram");
  EXPECT_EQ(icon_png_of(env, "wuwa-cn").w, 256);
  // the monogram is retried on the next run (the downloads came back) and replaced by the real icon
  net.icons_up = true;
  net.pics_up = true;
  const auto second = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  EXPECT_EQ(second.body["icons"]["wuwa-cn"], "steam-clienticon");
  EXPECT_EQ(icon_png_of(env, "wuwa-cn").px[0], 60);
}

TEST(Host, AnIconBelowSixtyFourPixelsIsNotAnIcon) {
  sparxie::HostEnv env = vendor_env("sparxie-host-refresh-icon-small");
  VendorNet net;
  net.icon_side = 32;  // Steam's old community icon size
  auto get_url = [&](const std::string &url) { return net.get(url); };
  auto post_url = [&](const std::string &url, const std::string &body) { return net.post(url, body); };
  const auto first = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  ASSERT_TRUE(first.status.ok) << first.body.dump();
  EXPECT_EQ(first.body["icons"]["wuwa-global"], "monogram");
  EXPECT_EQ(first.body["icons"]["arknights-cn"], "monogram");
  EXPECT_EQ(icon_png_of(env, "wuwa-global").w, 256);
}

TEST(Host, TheArknightsWordmarkIsDrawnFromTheSitesSvgAndKeptLikeAnyLogo) {
  sparxie::HostEnv env = vendor_env("sparxie-host-refresh-ak-logo");
  VendorNet net;
  auto get_url = [&](const std::string &url) { return net.get(url); };
  auto post_url = [&](const std::string &url, const std::string &body) { return net.post(url, body); };
  const auto first = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  ASSERT_TRUE(first.status.ok) << first.body.dump();
  EXPECT_EQ(first.body["sources"]["arknights-cn"], "hypergryph");
  bool kept = false;
  for (const auto &entry : fs::directory_iterator(env.host_data / "posters" / "arknights-cn"))
    if (entry.path().filename().string().find("-logo.bin") != std::string::npos) {
      std::ifstream in(entry.path(), std::ios::binary);
      const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      const sparxie::Rgba logo = sparxie::decode_image(reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size());
      kept = logo.w == 1016 && logo.h == 476;
    }
  EXPECT_TRUE(kept) << "a 1016 px wide PNG of the drawn wordmark";
  // the launcher art shows the painted title where the hero is cut: the wordmark is for the portrait cover only
  EXPECT_EQ(sparxie::json::parse(std::ifstream(env.host_data / "posters" / "arknights-cn" / "index.json"))["logoCoverOnly"], true);
  EXPECT_EQ(sparxie::json::parse(std::ifstream(env.host_data / "posters" / "nte-cn" / "index.json"))["logoCoverOnly"], false);
}

TEST(Host, AComposedCoverOfAnOlderCompositionIsMadeAgainFromTheCacheAndACapsuleIsLeftAlone) {
  sparxie::HostEnv env = vendor_env("sparxie-host-refresh-cover-rev");
  VendorNet net;
  auto get_url = [&](const std::string &url) { return net.get(url); };
  auto post_url = [&](const std::string &url, const std::string &body) { return net.post(url, body); };
  ASSERT_TRUE(sparxie::refresh_official(env, get_url, decode_test_picture, post_url).status.ok);
  const auto kind_of = [&](const char *id) { return sparxie::json::parse(std::ifstream(env.host_data / "posters" / id / "index.json")); };
  EXPECT_EQ(kind_of("nte-cn")["coverKind"], "composed");
  EXPECT_EQ(kind_of("nte-cn")["coverRev"], 1);
  EXPECT_EQ(kind_of("endfield-global")["coverKind"], "capsule");
  EXPECT_EQ(kind_of("wuwa-cn")["coverKind"], "placeholder");
  // an install cached by an older composition: its cover is wrong and its index says revision 0
  const fs::path composed = cover_of(env, "nte-cn");
  const fs::path capsule = cover_of(env, "endfield-global");
  const auto read = [](const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  };
  const std::string capsule_before = read(capsule);
  // what a quiet run fetches (the titles that only have a placeholder ask their launcher again each run)
  net.pictures = 0;
  ASSERT_TRUE(sparxie::refresh_official(env, get_url, decode_test_picture, post_url).status.ok);
  const int quiet_pictures = net.pictures;
  for (const char *id : { "nte-cn", "endfield-global" }) {
    sparxie::json index = kind_of(id);
    index["coverRev"] = 0;
    std::ofstream out(env.host_data / "posters" / id / "index.json");
    out << index.dump();
  }
  { std::ofstream out(composed, std::ios::binary | std::ios::trunc); out << "old"; }
  net.pictures = 0;
  const auto again = sparxie::refresh_official(env, get_url, decode_test_picture, post_url);
  ASSERT_TRUE(again.status.ok);
  const std::string rewritten = read(composed);
  const sparxie::Rgba cover = sparxie::decode_image(reinterpret_cast<const std::uint8_t *>(rewritten.data()), rewritten.size());
  EXPECT_EQ(cover.w, 600);
  EXPECT_EQ(cover.h, 900);
  EXPECT_EQ(kind_of("nte-cn")["coverRev"], 1);
  EXPECT_EQ(read(capsule), capsule_before) << "a finished capsule is never recomposed";
  EXPECT_EQ(net.pictures, quiet_pictures) << "the recomposition fetches nothing more than a quiet run";
}

// Without the touch interface the unlock is all Sparxie installs (it refuses a profile with both off), so a Star Rail keyboard application keeps it at the native tiers too.
TEST(Host, AStarRailKeyboardProfileKeepsTheUnlockAtTheNativeTiers) {
  const fs::path dir = fs::temp_directory_path() / "sparxie-starrail-kbm-unlock";
  fs::remove_all(dir);
  int n = 0;
  for (const char *input : { "kbm", "touch" }) {
    for (const int fps : { 30, 60, 120 }) {
      sparxie::ProfileDraft draft;
      draft.game = "starrail";
      draft.display_name = "star";
      draft.executable = "C:\\S\\StarRail.exe";
      draft.options = sparxie::default_options();
      draft.options["input"] = input;
      draft.options["fps"] = fps;
      ASSERT_TRUE(sparxie::add_profile(dir, draft, {}).status.ok);
      const auto profile = sparxie::read_store(dir).document["profiles"][n++];
      const auto &hoyo = profile["hoyo"];
      const bool kbm = std::string(input) == "kbm";
      EXPECT_EQ(profile.value("disableTouchUi", false), kbm) << input << " " << fps;
      EXPECT_EQ(hoyo["fpsUnlockEnabled"], kbm) << input << " " << fps;
    }
  }
}

TEST(InstallVersion, APackageImportedBeforeItsReleaseWasKnownShowsTheRelease) {
  const fs::path root = fs::temp_directory_path() / "sparxie-version-relabel";
  sparxie::HostEnv env = kbm_env(root);
  {
    std::ofstream seed(env.install_root / "components" / "sparxie" / "component.json");
    seed << R"x({"version":"unknown","verified":false,"sha256":"53bc95771fb0f8883605b33aae4acb19f66fac0d81323359488d57028763062a"})x";
  }
  EXPECT_EQ(sparxie::component_status(env).body["version"], "0.2.1");
  fs::remove_all(root);
}

TEST(GraphicsApi, TheArgumentJoinsTheOnesThePersonTypedAndLeavesAgain) {
  using sparxie::with_graphics_argument;
  EXPECT_EQ(with_graphics_argument("", "-force-d3d12", {}), "-force-d3d12");
  EXPECT_EQ(with_graphics_argument("-foo  \"a b\"", "-force-d3d12", {}), "-foo  \"a b\" -force-d3d12");
  EXPECT_EQ(with_graphics_argument("-force-d3d12 -foo", "-force-d3d12", {}), "-force-d3d12 -foo");
  EXPECT_EQ(with_graphics_argument("-force-d3d11 -foo", "-force-d3d12", { "-force-d3d11" }), "-foo -force-d3d12");
  EXPECT_EQ(with_graphics_argument("-foo -force-d3d12 -bar", "", { "-force-d3d12" }), "-foo -bar");
  // with no choice, an argument the host never put there stays
  EXPECT_EQ(with_graphics_argument("-force-d3d11 -foo", "", {}), "-force-d3d11 -foo");
  EXPECT_EQ(with_graphics_argument("-force-d3d12", "", { "-force-d3d12" }), "");
}

TEST(GraphicsApi, EachTitleTakesItsOwnItemAndSpelling) {
  using sparxie::graphics_api_argument;
  EXPECT_EQ(graphics_api_argument("genshin", { { "dxVersion", "dx12" } }), "-force-d3d12");
  EXPECT_EQ(graphics_api_argument("starrail", { { "dxVersion", "dx11" } }), "-force-d3d11");
  EXPECT_EQ(graphics_api_argument("starrail", { { "dxVersion", "auto" } }), "");
  EXPECT_EQ(graphics_api_argument("zzz", { { "graphicsApi", "12" } }), "-use-d3d12");
  EXPECT_EQ(graphics_api_argument("zzz", { { "graphicsApi", "11.0" } }), "");
  EXPECT_EQ(graphics_api_argument("endfield", { { "dxVersion", "dx12" } }), "");
  EXPECT_EQ(graphics_api_argument("genshin", sparxie::json::object()), "");
}

namespace {
  std::string
  profile_arguments(const fs::path &data) {
    const auto store = sparxie::read_store(data);
    const auto &profile = store.document.at("profiles").at(0);
    return profile.contains("launch") ? profile.at("launch").value("extraArguments", std::string()) : std::string();
  }
  void
  type_arguments(const fs::path &data, const std::string &arguments) {
    sparxie::json document = sparxie::read_store(data).document;
    document["profiles"][0]["launch"] = { { "borderless", true }, { "extraArguments", arguments } };
    std::ofstream out(data / "config.json", std::ios::binary | std::ios::trunc);
    out << document.dump(2);
  }
  sparxie::json
  first_app(const sparxie::HostEnv &env) {
    std::ifstream in(env.apps_file);
    return sparxie::json::parse(in)["apps"][0];
  }
}  // namespace

TEST(GraphicsApi, ASparxieApplicationCarriesTheChoiceInItsProfile) {
  const fs::path root = fs::temp_directory_path() / "sparxie-graphics-api";
  sparxie::HostEnv env = kbm_env(root);
  const auto made = sparxie::create_app(env, { { "path", (root / "game" / "YuanShen.exe").string() }, { "mode", "touch" }, { "name", "Genshin" }, { "settings", { { "dxVersion", "dx12" } } } });
  ASSERT_TRUE(made.status.ok) << made.status.error;
  EXPECT_EQ(profile_arguments(env.data_dir), "-force-d3d12");
  EXPECT_EQ(first_app(env)["cmd"].get<std::string>().find("-force-d3d12"), std::string::npos) << "the argument is Sparxie's, not the launcher's";

  type_arguments(env.data_dir, "-force-d3d12 -mine");
  ASSERT_TRUE(sparxie::update_app(env, 0, { { "settings", { { "dxVersion", "dx11" } } } }).status.ok);
  EXPECT_EQ(profile_arguments(env.data_dir), "-mine -force-d3d11");
  EXPECT_EQ(sparxie::read_store(env.data_dir).document["profiles"][0]["launch"]["borderless"], true) << "the rest of the launch settings stays";

  ASSERT_TRUE(sparxie::update_app(env, 0, { { "settings", sparxie::json::object() } }).status.ok);
  EXPECT_EQ(profile_arguments(env.data_dir), "-mine");
  EXPECT_FALSE(first_app(env)["sparxie"].contains("sparxieArguments"));

  // with no choice the host leaves what the person types alone, also at a launch
  type_arguments(env.data_dir, "-force-d3d12");
  const auto app = first_app(env);
  sparxie::prepare_launch(env, "Genshin", app["cmd"].get<std::string>(), {}, nullptr);
  EXPECT_EQ(profile_arguments(env.data_dir), "-force-d3d12");
  fs::remove_all(root);
}

TEST(GraphicsApi, AChoiceSavedWhileSparxieWasOpenReachesTheProfileAtTheNextLaunch) {
  const fs::path root = fs::temp_directory_path() / "sparxie-graphics-api-open";
  sparxie::HostEnv env = kbm_env(root);
  ASSERT_TRUE(sparxie::create_app(env, { { "path", (root / "game" / "YuanShen.exe").string() }, { "mode", "touch" }, { "name", "Genshin" }, { "settings", { { "dxVersion", "dx12" } } } }).status.ok);
  env.process_running = [](const std::vector<std::string> &names) { return std::find(names.begin(), names.end(), "Sparxie.exe") != names.end(); };
  ASSERT_TRUE(sparxie::update_app(env, 0, { { "settings", sparxie::json::object() } }).status.ok);
  EXPECT_EQ(profile_arguments(env.data_dir), "-force-d3d12");
  env.process_running = [](const std::vector<std::string> &) { return false; };
  const auto app = first_app(env);
  sparxie::prepare_launch(env, "Genshin", app["cmd"].get<std::string>(), {}, nullptr);
  EXPECT_EQ(profile_arguments(env.data_dir), "");
  fs::remove_all(root);
}

TEST(CustomArguments, TheyGoInAndOutAsOneRunBesideWhatThePersonTyped) {
  using sparxie::with_launch_arguments;
  EXPECT_EQ(with_launch_arguments("-mine 3", "", {}, "-quality 3", {}), "-mine 3 -quality 3");
  EXPECT_EQ(with_launch_arguments("-mine 3 -quality 3", "", {}, "-quality 3", { "-quality 3" }), "-mine 3 -quality 3");
  EXPECT_EQ(with_launch_arguments("-mine 3 -quality 3 -later", "", {}, "-quality 2", { "-quality 3" }), "-mine 3 -later -quality 2");
  EXPECT_EQ(with_launch_arguments("-quality 3 -mine 3", "", {}, "", { "-quality 3" }), "-mine 3");
  EXPECT_EQ(with_launch_arguments("-force-d3d11 -a", "-force-d3d12", { "-force-d3d11" }, "-b", {}), "-a -force-d3d12 -b");
  // what already reads as chosen is not moved around
  EXPECT_EQ(with_launch_arguments("-b -force-d3d12 -a", "-force-d3d12", {}, "-b", { "-b" }), "-b -force-d3d12 -a");
}

TEST(CustomArguments, EverySparxieTitleHasThemOnOneLine) {
  using sparxie::sparxie_custom_arguments;
  for (const char *game : { "genshin", "starrail", "zzz", "endfield" })
    EXPECT_EQ(sparxie_custom_arguments(game, { { "customArgs", " -a  1\n-b\t" } }), "-a 1 -b") << game;
  EXPECT_EQ(sparxie_custom_arguments("hi3", { { "customArgs", "-a" } }), "");
  EXPECT_EQ(sparxie_custom_arguments("endfield", { { "customArgs", "-a & calc" } }), "");
  const auto catalog = sparxie::catalog_json(false);
  for (const auto &game : catalog) {
    if (game["game"] != "endfield") continue;
    ASSERT_EQ(game["settings"].size(), 1u);
    EXPECT_EQ(game["settings"][0]["key"], "customArgs");
    EXPECT_EQ(game["settingsManaged"], false);
  }
}

TEST(CustomArguments, ASparxieApplicationCarriesThemInItsProfile) {
  const fs::path root = fs::temp_directory_path() / "sparxie-custom-arguments";
  sparxie::HostEnv env = kbm_env(root);
  const auto made = sparxie::create_app(env, { { "path", (root / "game" / "YuanShen.exe").string() }, { "mode", "touch" }, { "name", "Genshin" }, { "settings", { { "customArgs", "-quality 3" }, { "dxVersion", "dx12" } } } });
  ASSERT_TRUE(made.status.ok) << made.status.error;
  EXPECT_EQ(profile_arguments(env.data_dir), "-force-d3d12 -quality 3");
  type_arguments(env.data_dir, "-mine -force-d3d12 -quality 3");
  ASSERT_TRUE(sparxie::update_app(env, 0, { { "settings", { { "customArgs", "-other" } } } }).status.ok);
  EXPECT_EQ(profile_arguments(env.data_dir), "-mine -other");
  ASSERT_TRUE(sparxie::update_app(env, 0, { { "settings", sparxie::json::object() } }).status.ok);
  EXPECT_EQ(profile_arguments(env.data_dir), "-mine");
  EXPECT_FALSE(first_app(env)["sparxie"].contains("sparxieCustomArguments"));
  fs::remove_all(root);
}

TEST(CustomArguments, AShorterChoiceTakesTheWholeEarlierRunOut) {
  using sparxie::with_launch_arguments;
  EXPECT_EQ(with_launch_arguments("-quality 3 -windowed", "", {}, "-quality 3", { "-quality 3 -windowed" }), "-quality 3");
  EXPECT_EQ(with_launch_arguments("-mine -a -b", "", {}, "-a", { "-a -b" }), "-mine -a");
  // a record of two (the second was never written): the longer run that is there goes whole, whichever comes first in the record
  EXPECT_EQ(with_launch_arguments("-a -b", "", {}, "-c", { "-a", "-a -b" }), "-c");
  EXPECT_EQ(with_launch_arguments("-a -b", "", {}, "", { "-a -b", "-a" }), "");
}

TEST(CustomArguments, WhatThePersonTypedAlreadyIsNotTheHosts) {
  using sparxie::LaunchOwnership;
  using sparxie::with_launch_arguments;
  LaunchOwnership owned;
  EXPECT_EQ(with_launch_arguments("-quality 3 -force-d3d12", "-force-d3d12", {}, "-quality 3", {}, &owned), "-quality 3 -force-d3d12");
  EXPECT_FALSE(owned.api);
  EXPECT_FALSE(owned.run);
  EXPECT_EQ(with_launch_arguments("-mine", "-force-d3d12", {}, "-quality 3", {}, &owned), "-mine -force-d3d12 -quality 3");
  EXPECT_TRUE(owned.api);
  EXPECT_TRUE(owned.run);
  EXPECT_EQ(with_launch_arguments("-mine -force-d3d12 -quality 3", "-force-d3d12", { "-force-d3d12" }, "-quality 3", { "-quality 3" }, &owned), "-mine -force-d3d12 -quality 3");
  EXPECT_TRUE(owned.api);
  EXPECT_TRUE(owned.run);
  // a change from the host's own run to one the person typed
  EXPECT_EQ(with_launch_arguments("-typed -old", "", {}, "-typed", { "-old" }, &owned), "-typed");
  EXPECT_FALSE(owned.run);

  const fs::path root = fs::temp_directory_path() / "sparxie-arguments-typed";
  sparxie::HostEnv env = kbm_env(root);
  ASSERT_TRUE(sparxie::create_app(env, { { "path", (root / "game" / "YuanShen.exe").string() }, { "mode", "touch" }, { "name", "Genshin" } }).status.ok);
  type_arguments(env.data_dir, "-force-d3d12 -quality 3");
  ASSERT_TRUE(sparxie::update_app(env, 0, { { "settings", { { "customArgs", "-quality 3" }, { "dxVersion", "dx12" } } } }).status.ok);
  EXPECT_FALSE(first_app(env)["sparxie"].contains("sparxieArguments"));
  EXPECT_FALSE(first_app(env)["sparxie"].contains("sparxieCustomArguments"));
  ASSERT_TRUE(sparxie::update_app(env, 0, { { "settings", sparxie::json::object() } }).status.ok);
  EXPECT_EQ(profile_arguments(env.data_dir), "-force-d3d12 -quality 3");
  // the same while Sparxie is open, written at the next launch
  env.process_running = [](const std::vector<std::string> &names) { return std::find(names.begin(), names.end(), "Sparxie.exe") != names.end(); };
  ASSERT_TRUE(sparxie::update_app(env, 0, { { "settings", { { "customArgs", "-quality 3" } } } }).status.ok);
  EXPECT_FALSE(first_app(env)["sparxie"].contains("sparxieCustomArguments"));
  fs::remove_all(root);
}

TEST(CustomArguments, WhatStandsBetweenQuotesIsLeftAsTyped) {
  using sparxie::with_graphics_argument;
  using sparxie::with_launch_arguments;
  const std::string typed = "-log \"a -force-d3d11 b\"";
  EXPECT_EQ(with_graphics_argument(typed, "-force-d3d12", { "-force-d3d11" }), typed + " -force-d3d12");
  EXPECT_EQ(with_launch_arguments(typed + " -old", "", {}, "", { "-old" }), typed);
  EXPECT_EQ(with_launch_arguments("-log \"x -a y\" -a", "", {}, "", { "-a" }), "-log \"x -a y\"");
  EXPECT_EQ(with_launch_arguments("-dir=\"c d\" -force-d3d11", "-force-d3d12", {}, "", {}), "-dir=\"c d\" -force-d3d12");
  // a quoted API argument is the same argument
  EXPECT_EQ(with_graphics_argument("\"-force-d3d11\" -mine", "-force-d3d12", {}), "-mine -force-d3d12");
  EXPECT_EQ(with_graphics_argument("\"-force-d3d12\"", "-force-d3d12", {}), "\"-force-d3d12\"");
  // a quote nothing closes does not swallow what the host appends: it comes out again
  const std::string open = with_launch_arguments("-x \"y", "", {}, "-a", {});
  EXPECT_EQ(open, "-x \"y -a");
  EXPECT_EQ(with_launch_arguments(open, "", {}, "", { "-a" }), "-x \"y");
}

TEST(CustomArguments, ArgumentsWrittenAgainstEachOtherAreSetApart) {
  using sparxie::sparxie_custom_arguments;
  EXPECT_EQ(sparxie_custom_arguments("genshin", { { "customArgs", "\"-a\"\"-b\"" } }), "\"-a\" \"-b\"");
  EXPECT_EQ(sparxie_custom_arguments("genshin", { { "customArgs", "\"-a\"-b  -c" } }), "\"-a\" -b -c");
}

TEST(CustomArguments, AnApplicationListThatCannotBeSavedLeavesTheProfileAsItWas) {
  const fs::path root = fs::temp_directory_path() / "sparxie-arguments-undo";
  sparxie::HostEnv env = kbm_env(root);
  ASSERT_TRUE(sparxie::create_app(env, { { "path", (root / "game" / "YuanShen.exe").string() }, { "mode", "touch" }, { "name", "Genshin" }, { "settings", { { "customArgs", "-old" } } } }).status.ok);
  const auto write_bits = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
  fs::permissions(env.apps_file, write_bits, fs::perm_options::remove);
  const auto failed = sparxie::update_app(env, 0, { { "settings", { { "customArgs", "-other" } } } });
  fs::permissions(env.apps_file, write_bits, fs::perm_options::add);
  EXPECT_EQ(failed.status.error_code, "apps_write_failed") << failed.status.error;
  EXPECT_EQ(profile_arguments(env.data_dir), "-old");
  ASSERT_TRUE(sparxie::update_app(env, 0, { { "settings", sparxie::json::object() } }).status.ok);
  EXPECT_EQ(profile_arguments(env.data_dir), "");
  fs::remove_all(root);
}

TEST(NothingOfSparxie, ADirectApplicationThatTurnsTheUnlockOnGetsAProfileWithTheNewOptions) {
  const fs::path root = fs::temp_directory_path() / "sparxie-nothing-new-profile";
  sparxie::HostEnv env = kbm_env(root);
  ASSERT_TRUE(sparxie::create_app(env, { { "path", (root / "game" / "YuanShen.exe").string() }, { "mode", "touch" }, { "name", "Genshin" }, { "options", { { "input", "kbm" }, { "fpsUnlock", false } } } }).status.ok);
  ASSERT_EQ(first_app(env)["sparxie"]["mode"], "pc");
  ASSERT_TRUE(sparxie::update_app(env, 0, { { "mode", "touch" }, { "options", { { "input", "kbm" }, { "fpsUnlock", true } } } }).status.ok);
  const auto profile = sparxie::read_store(env.data_dir).document["profiles"].at(0);
  EXPECT_EQ(profile["hoyo"]["fpsUnlockEnabled"], true) << profile.dump();
  EXPECT_EQ(profile["disableTouchUi"], true);
  fs::remove_all(root);
}

TEST(CustomArguments, ASaveThatChangesOptionsAndArgumentsWritesSparxieOnce) {
  const fs::path root = fs::temp_directory_path() / "sparxie-arguments-one-write";
  sparxie::HostEnv env = kbm_env(root);
  ASSERT_TRUE(sparxie::create_app(env, { { "path", (root / "game" / "YuanShen.exe").string() }, { "mode", "touch" }, { "name", "Genshin" }, { "settings", { { "customArgs", "-old" } } } }).status.ok);
  const auto backups = [&env]() {
    int count = 0;
    for (const auto &entry : fs::directory_iterator(env.data_dir))
      if (entry.path().filename().string().rfind("config.backup-", 0) == 0) ++count;
    return count;
  };
  const int before = backups();
  ASSERT_TRUE(sparxie::update_app(env, 0, { { "options", { { "input", "touch" }, { "fpsUnlock", false } } }, { "settings", { { "customArgs", "-new" } } } }).status.ok);
  EXPECT_EQ(backups(), before + 1);
  EXPECT_EQ(profile_arguments(env.data_dir), "-new");
  EXPECT_EQ(first_app(env)["sparxie"]["sparxieCustomArguments"], sparxie::json::array({ "-new" }));
  // a change of the settings alone, which writes the profile for the priority
  ASSERT_TRUE(sparxie::update_app(env, 0, { { "settings", { { "customArgs", "-later" } } } }).status.ok);
  EXPECT_EQ(backups(), before + 2);
  EXPECT_EQ(profile_arguments(env.data_dir), "-later");
  // and the arguments still go back when the application list cannot be saved
  const auto write_bits = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
  fs::permissions(env.apps_file, write_bits, fs::perm_options::remove);
  const auto failed = sparxie::update_app(env, 0, { { "options", { { "input", "touch" }, { "fpsUnlock", true } } }, { "settings", { { "customArgs", "-never" } } } });
  fs::permissions(env.apps_file, write_bits, fs::perm_options::add);
  EXPECT_EQ(failed.status.error_code, "apps_write_failed") << failed.status.error;
  EXPECT_EQ(profile_arguments(env.data_dir), "-later");
  fs::remove_all(root);
}

TEST(Outdated, ReleasesAreOrderedByTheirNumbers) {
  EXPECT_TRUE(sparxie::later_release("0.10.0", "0.2.0"));
  EXPECT_FALSE(sparxie::later_release("0.2.0", "0.10.0"));
  EXPECT_TRUE(sparxie::later_release("0.2.1", "0.2.0"));
  EXPECT_FALSE(sparxie::later_release("0.2.1", "0.2.1"));
  EXPECT_TRUE(sparxie::later_release("0.1.0-preview.10", "0.1.0-preview.9"));
}

TEST(NothingOfSparxie, KeyboardWithTheUnlockOffStartsDirectlyAndKeyboardWithItGoesThroughSparxie) {
  const fs::path root = fs::temp_directory_path() / "sparxie-nothing-create";
  sparxie::HostEnv env = kbm_env(root);
  const std::string game = (root / "game" / "YuanShen.exe").string();
  const auto direct = sparxie::create_app(env, { { "path", game }, { "mode", "touch" }, { "name", "Direct" }, { "options", { { "input", "kbm" }, { "fpsUnlock", false } } }, { "settings", { { "customArgs", "-mine" } } } });
  ASSERT_TRUE(direct.status.ok) << direct.status.error;
  EXPECT_EQ(direct.body["app"]["sparxie"]["mode"], "pc");
  const std::string cmd = direct.body["app"]["cmd"].get<std::string>();
  EXPECT_EQ(cmd.find("sparxie-launch"), std::string::npos) << cmd;
  EXPECT_NE(cmd.find("-mine"), std::string::npos) << "a direct start carries the launch arguments itself: " << cmd;
  EXPECT_FALSE(fs::exists(env.data_dir / "config.json"));
  const auto unlocked = sparxie::create_app(env, { { "path", game }, { "mode", "touch" }, { "name", "Unlocked" }, { "options", { { "input", "kbm" }, { "fpsUnlock", true } } } });
  ASSERT_TRUE(unlocked.status.ok) << unlocked.status.error;
  EXPECT_EQ(unlocked.body["app"]["sparxie"]["mode"], "touch");
  const auto touch = sparxie::create_app(env, { { "path", game }, { "mode", "touch" }, { "name", "Touch" }, { "options", { { "input", "touch" }, { "fpsUnlock", false } } } });
  ASSERT_TRUE(touch.status.ok) << touch.status.error;
  EXPECT_EQ(touch.body["app"]["sparxie"]["mode"], "touch") << "the touch interface is a Sparxie feature";
  fs::remove_all(root);
}

TEST(NothingOfSparxie, ASavedApplicationFollowsTheRuleBothWaysAndAnOlderOneAtHostStart) {
  const fs::path root = fs::temp_directory_path() / "sparxie-nothing-switch";
  sparxie::HostEnv env = kbm_env(root);
  fs::create_directories(env.install_root / "tools");
  { std::ofstream out(env.install_root / "tools" / "sparxie-launch.exe"); out << "x"; }
  const sparxie::json on = { { "input", "kbm" }, { "fpsUnlock", true } };
  const sparxie::json off = { { "input", "kbm" }, { "fpsUnlock", false } };
  ASSERT_TRUE(sparxie::create_app(env, { { "path", (root / "game" / "YuanShen.exe").string() }, { "mode", "touch" }, { "name", "Genshin" }, { "options", on } }).status.ok);
  EXPECT_EQ(first_app(env)["wait-all"], false);
  ASSERT_TRUE(sparxie::update_app(env, 0, { { "mode", "touch" }, { "options", off } }).status.ok);
  EXPECT_EQ(first_app(env)["sparxie"]["mode"], "pc");
  EXPECT_EQ(first_app(env)["cmd"].get<std::string>().find("sparxie-launch"), std::string::npos);
  EXPECT_FALSE(first_app(env).contains("wait-all"));
  ASSERT_TRUE(sparxie::update_app(env, 0, { { "mode", "touch" }, { "options", on } }).status.ok);
  EXPECT_EQ(first_app(env)["sparxie"]["mode"], "touch");
  EXPECT_EQ(sparxie::read_store(env.data_dir).document["profiles"].size(), 1u) << "the profile is used again";
  // an application of an earlier build: through the launcher with the unlock off
  sparxie::json apps;
  { std::ifstream in(env.apps_file); apps = sparxie::json::parse(in); }
  apps["apps"][0]["sparxie"]["options"]["fpsUnlock"] = false;
  { std::ofstream out(env.apps_file, std::ios::trunc); out << apps.dump(2); }
  EXPECT_GT(sparxie::attach_official_covers(env), 0);
  EXPECT_EQ(first_app(env)["sparxie"]["mode"], "pc");
  EXPECT_EQ(first_app(env)["cmd"].get<std::string>().find("sparxie-launch"), std::string::npos);
  EXPECT_FALSE(first_app(env).contains("wait-all"));
  const sparxie::json settled = first_app(env);
  sparxie::attach_official_covers(env);
  EXPECT_EQ(first_app(env), settled) << "a second start leaves it";
  fs::remove_all(root);
}

TEST(Outdated, OnlyReleasesBelowTheCurrentOneAreOutdated) {
  for (const char *old : { "0.2.0", "0.1.0", "0.1.0-preview.9", "0.0.9" }) EXPECT_TRUE(sparxie::outdated_version(old)) << old;
  for (const char *current : { "0.2.1", "0.2.1-hotfix", "0.2.10", "0.3.0", "1.0.0", "", "unknown", "ci-4438b663e", "0.2" }) EXPECT_FALSE(sparxie::outdated_version(current)) << current;
}

TEST(Outdated, TheStatusNamesAnOutdatedInstallByItsPackageOrItsAppFolder) {
  const fs::path root = fs::temp_directory_path() / "sparxie-outdated-status";
  sparxie::HostEnv env = kbm_env(root);
  const fs::path component = env.install_root / "components" / "sparxie";
  const auto outdated = [&env]() {
    sparxie::HostEnv fresh = env;
    fresh.sparxie_exe.clear();
    return sparxie::component_status(fresh).body["outdatedVersion"].get<std::string>();
  };
  const auto record = [&component](const char *text) {
    std::ofstream out(component / "component.json", std::ios::trunc);
    out << text;
  };
  record(R"x({"version":"0.2.0","sha256":"fad15aed3d516fdd76c2c093c4c6c2c615dc05ba8e81b40b66a815143ddb1a7b"})x");
  EXPECT_EQ(outdated(), "0.2.0");
  record(R"x({"version":"unknown","sha256":"53bc95771fb0f8883605b33aae4acb19f66fac0d81323359488d57028763062a"})x");
  EXPECT_EQ(outdated(), "") << "the pinned current release, whatever its folder is called";
  // a package this host does not know says it by its app folder
  record(R"x({"version":"unknown","sha256":"00"})x");
  { std::ofstream out(component / "version.ini", std::ios::trunc); out << "exe_path=app-0.1.0-preview.9\\Sparxie.Desktop.exe\n"; }
  EXPECT_EQ(outdated(), "0.1.0-preview.9");
  { std::ofstream out(component / "version.ini", std::ios::trunc); out << "exe_path=app-0.3.0\\Sparxie.Desktop.exe\n"; }
  EXPECT_EQ(outdated(), "");
  EXPECT_EQ(sparxie::component_status(env).body["latestVersion"], "0.2.1");
  fs::remove_all(root);
}

TEST(CustomArguments, TooLongIsAnErrorOfTheSaveAndNothingIsWritten) {
  const fs::path root = fs::temp_directory_path() / "sparxie-arguments-long";
  sparxie::HostEnv env = kbm_env(root);
  const std::string game = (root / "game" / "YuanShen.exe").string();
  const std::string longest(600, 'a');
  const auto refused = sparxie::create_app(env, { { "path", game }, { "mode", "touch" }, { "name", "Genshin" }, { "settings", { { "customArgs", longest } } } });
  EXPECT_EQ(refused.status.error_code, "arguments_too_long") << refused.status.error;
  EXPECT_FALSE(fs::exists(env.data_dir / "config.json"));
  EXPECT_FALSE(fs::exists(env.apps_file));
  ASSERT_TRUE(sparxie::create_app(env, { { "path", game }, { "mode", "touch" }, { "name", "Genshin" } }).status.ok);
  // what the person typed in Sparxie counts into the same limit
  type_arguments(env.data_dir, std::string(500, 'b'));
  const auto over = sparxie::update_app(env, 0, { { "name", "Renamed" }, { "settings", { { "customArgs", std::string(20, 'a') } } } });
  EXPECT_EQ(over.status.error_code, "arguments_too_long") << over.status.error;
  EXPECT_EQ(first_app(env)["name"], "Genshin");
  EXPECT_EQ(profile_arguments(env.data_dir), std::string(500, 'b'));
  // counted as Sparxie counts: a Chinese character is one, though it is three bytes
  EXPECT_EQ(sparxie::launch_arguments_length("\xE4\xB8\xAD-a"), 3u);
  fs::remove_all(root);
}
