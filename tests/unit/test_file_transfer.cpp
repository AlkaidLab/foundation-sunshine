/**
 * @file tests/unit/test_file_transfer.cpp
 * @brief Files offered through the clipboard: listing, ids, ranges and the HTTP answers.
 */
#include "src/config.h"
#include "src/file_transfer/file_transfer.h"
#include "src/file_transfer/file_transfer_http.h"

#include <array>
#include <boost/asio.hpp>
#include <filesystem>
#include <fstream>
#include <future>
#include <gtest/gtest.h>
#include <map>
#include <random>
#include <regex>
#include <thread>
#include <vector>

#ifndef _WIN32
  #include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {
  std::string
  utf8(const fs::path &p) {
    const auto s = p.u8string();
    return std::string(reinterpret_cast<const char *>(s.data()), s.size());
  }

  class FileTransfer: public testing::Test {
  protected:
    fs::path root;
    bool previous_sync = false;

    void
    SetUp() override {
      previous_sync = config::input.clipboard_sync;
      config::input.clipboard_sync = true;
      root = fs::temp_directory_path() / ("file_transfer_test_" + std::to_string(std::random_device {}()));
      fs::create_directories(root / "dir" / "sub");
      write(root / "a.txt", "hello");
      write(root / "dir" / "b.bin", std::string(1000, 'x'));
      write(root / "dir" / "sub" / "c.txt", "");
      file_transfer::clear();
    }

    void
    TearDown() override {
      file_transfer::clear();
      std::error_code ec;
      fs::remove_all(root, ec);
      config::input.clipboard_sync = previous_sync;
    }

    static void
    write(const fs::path &p, const std::string &content) {
      std::ofstream out(p, std::ios::binary);
      out << content;
    }

    /// Run handle_download against a recording channel; returns the JSON written, or "<file>" when a file was admitted.
    std::string
    download(const std::string &id, const std::string &index, const web::CaseInsensitiveMultimap &headers = {}) {
      auto req = std::make_shared<web::Request>();
      req->method = "GET";
      req->path = "/api/v1/file-transfer/" + id + (index.empty() ? "" : "/" + index);
      req->header = headers;
      static const std::regex pattern(file_transfer_http::kDownloadRoute);
      static const std::regex single(file_transfer_http::kSingleFileRoute);
      EXPECT_TRUE(std::regex_match(req->path, req->path_match, index.empty() ? single : pattern));
      std::string output;
      bool file = false;
      web::detail::ResponseChannel channel;
      channel.send = [&output](std::string bytes, auto completion, bool, bool) {
        output += bytes;
        if (completion) completion(web::error_code {});
      };
      channel.begin_stream = [](bool) {};
      channel.closed = [] { return false; };
      channel.abort = [] {};
      channel.send_file = [&file](auto) { file = true; };
      file_transfer_http::https_server_t::Response response(*req, std::move(channel));
      file_transfer_http::handle_download(response, *req);
      response.send();
      return file ? std::string("<file>") : output;
    }
  };
}  // namespace

TEST_F(FileTransfer, ListsFilesAndFoldersParentsFirst) {
  const auto result = file_transfer::register_paths({ utf8(root / "a.txt"), utf8(root / "dir") }, "clipboard");
  ASSERT_TRUE(result.offer) << result.error;
  const auto &entries = result.offer->entries;
  ASSERT_EQ(entries.size(), 5u);
  EXPECT_EQ(entries[0].path, "a.txt");
  EXPECT_EQ(entries[0].size, 5u);
  EXPECT_FALSE(entries[0].dir);
  EXPECT_EQ(entries[1].path, "dir");
  EXPECT_TRUE(entries[1].dir);
  std::map<std::string, std::size_t> position;
  for (std::size_t i = 0; i < entries.size(); ++i) position[entries[i].path] = i;
  ASSERT_TRUE(position.contains("dir/sub"));
  ASSERT_TRUE(position.contains("dir/sub/c.txt"));
  ASSERT_TRUE(position.contains("dir/b.bin"));
  EXPECT_LT(position["dir/sub"], position["dir/sub/c.txt"]);
  EXPECT_EQ(result.offer->total_size, 1005u);
  EXPECT_TRUE(file_transfer::is_valid_id(result.offer->id));
  EXPECT_EQ(result.offer->source, "clipboard");

  const auto json = file_transfer::offer_json(*result.offer);
  EXPECT_EQ(json["version"], 2);
  EXPECT_EQ(json["type"], "files");
  EXPECT_EQ(json["source"], "clipboard");
  EXPECT_EQ(json["files"].size(), 5u);
  EXPECT_EQ(json["files"][0]["path"], "a.txt");
  EXPECT_GT(json["expires_in"].get<int>(), 0);
  EXPECT_FALSE(json.contains("download_url"));
}

TEST_F(FileTransfer, OneFileSentToTheClientKeepsTheSingleFileFields) {
  // What clients of the first version read: type "file", id, name, size, download_url.
  const auto sent = file_transfer::register_paths({ utf8(root / "a.txt") }, "send").offer;
  ASSERT_TRUE(sent);
  const auto json = file_transfer::offer_json(*sent);
  EXPECT_EQ(json["type"], "file");
  EXPECT_EQ(json["name"], "a.txt");
  EXPECT_EQ(json["size"], 5);
  EXPECT_EQ(json["mime"], "application/octet-stream");
  EXPECT_EQ(json["download_url"], "/api/v1/file-transfer/" + sent->id);
  EXPECT_EQ(sent->id.size(), 64u);
  EXPECT_TRUE(file_transfer::is_single_file(sent->id));

  // A copy, a folder or several files is type "files": a single-file client drops it.
  EXPECT_EQ(file_transfer::offer_json(*file_transfer::register_paths({ utf8(root / "a.txt") }, "clipboard").offer)["type"], "files");
  const auto folder = file_transfer::register_paths({ utf8(root / "dir") }, "send").offer;
  EXPECT_EQ(file_transfer::offer_json(*folder)["type"], "files");
  EXPECT_FALSE(file_transfer::is_single_file(folder->id));
}

TEST_F(FileTransfer, RefusesWhatItCannotOffer) {
  EXPECT_EQ(file_transfer::register_paths({}, "clipboard").error, "no_paths");
  const auto missing = file_transfer::register_paths({ utf8(root / "missing") }, "clipboard");
  EXPECT_EQ(missing.error, "not_found");
  EXPECT_EQ(missing.detail, utf8(root / "missing"));
  EXPECT_EQ(file_transfer::register_paths({ "relative/a.txt" }, "clipboard").error, "not_found");
  fs::create_directories(root / "other");
  write(root / "other" / "a.txt", "x");
  EXPECT_EQ(file_transfer::register_paths({ utf8(root / "a.txt"), utf8(root / "other" / "a.txt") }, "clipboard").error, "duplicate_name");

#ifndef _WIN32
  // A folder below that cannot be read fails the offer instead of going out empty
  // (root reads everything, so only checked as another user).
  if (geteuid() != 0) {
    fs::permissions(root / "dir" / "sub", fs::perms::none);
    const auto result = file_transfer::register_paths({ utf8(root / "dir") }, "clipboard");
    fs::permissions(root / "dir" / "sub", fs::perms::owner_all);
    EXPECT_EQ(result.error, "unreadable");
    EXPECT_NE(result.detail.find("sub"), std::string::npos) << result.detail;

    // A file the user cannot read fails at registration too, not at the paste.
    fs::permissions(root / "dir" / "b.bin", fs::perms::none);
    const auto file_result = file_transfer::register_paths({ utf8(root / "dir") }, "clipboard");
    fs::permissions(root / "dir" / "b.bin", fs::perms::owner_all);
    EXPECT_EQ(file_result.error, "unreadable");
    EXPECT_NE(file_result.detail.find("b.bin"), std::string::npos) << file_result.detail;
    EXPECT_NE(file_result.cause.find("system error"), std::string::npos) << file_result.cause;

    // A path that exists but cannot be reached is not "not found": the log says why.
    fs::permissions(root / "dir", fs::perms::none);
    const auto blocked = file_transfer::register_paths({ utf8(root / "dir" / "b.bin") }, "clipboard");
    fs::permissions(root / "dir", fs::perms::owner_all);
    EXPECT_EQ(blocked.error, "unreadable");
    EXPECT_NE(blocked.cause.find("system error"), std::string::npos) << blocked.cause;
  }

  // Names that are not UTF-8 would all become the same replacement characters.
  fs::create_directories(root / "names");
  write(root / "names" / std::string("\xff.txt"), "1");
  EXPECT_EQ(file_transfer::register_paths({ utf8(root / "names") }, "clipboard").error, "bad_name");
#endif
}

TEST(FileTransferInput, RegisteredPathsMustBeAbsoluteAndPlain) {
  EXPECT_FALSE(file_transfer::input_path("relative/a.txt"));
#ifdef _WIN32
  EXPECT_EQ(file_transfer::input_path("C:\\dir\\..\\a.txt")->native(), L"C:\\a.txt");
  // UNC paths (shares, mapped drives' targets, WSL) keep their leading "\\":
  // lexically_normal() would make them "\server\..." and relative.
  EXPECT_EQ(file_transfer::input_path("\\\\nas\\share\\dir\\a.txt")->native(), L"\\\\nas\\share\\dir\\a.txt");
  EXPECT_EQ(file_transfer::input_path("\\\\wsl.localhost\\Ubuntu\\home\\a.sh")->native(), L"\\\\wsl.localhost\\Ubuntu\\home\\a.sh");
  EXPECT_EQ(file_transfer::input_path("//nas/share/dir/")->native(), L"\\\\nas\\share\\dir");
  EXPECT_EQ(file_transfer::input_path("\\\\nas\\share")->filename().native(), L"share");
  EXPECT_FALSE(file_transfer::input_path("\\\\nas\\share\\..\\x"));
  EXPECT_FALSE(file_transfer::input_path("\\\\nas\\share\\.\\x"));
  EXPECT_FALSE(file_transfer::input_path("\\\\nas\\\\share"));
  EXPECT_FALSE(file_transfer::input_path("\\\\nas"));
#else
  EXPECT_EQ(file_transfer::input_path("/tmp/dir/../a.txt")->native(), "/tmp/a.txt");
#endif
}

TEST_F(FileTransfer, RelativePathsStayInsideTheOfferAndFitMaxPath) {
  EXPECT_EQ(file_transfer::relative_path("dir", fs::path("sub") / "c.txt"), "dir/sub/c.txt");
  EXPECT_EQ(file_transfer::relative_path("a.txt", {}), "a.txt");
  EXPECT_FALSE(file_transfer::relative_path("dir", fs::path("..") / "x"));
  EXPECT_FALSE(file_transfer::relative_path("", "x"));
  EXPECT_TRUE(file_transfer::relative_path("d", std::string(257, 'x')));
  EXPECT_FALSE(file_transfer::relative_path("d", std::string(258, 'x')));
  // Characters outside the BMP take two UTF-16 units each.
  std::string emoji;
  for (int i = 0; i < 128; ++i) emoji += "\xF0\x9F\x98\x80";
  EXPECT_TRUE(file_transfer::relative_path("d", fs::path(std::u8string(reinterpret_cast<const char8_t *>(emoji.data()), emoji.size()))));
  emoji += "\xF0\x9F\x98\x80";
  EXPECT_FALSE(file_transfer::relative_path("d", fs::path(std::u8string(reinterpret_cast<const char8_t *>(emoji.data()), emoji.size()))));
}

TEST_F(FileTransfer, OnlyOpenEndedRangesAreHonoured) {
  bool unsatisfiable = false;
  EXPECT_EQ(file_transfer::parse_range("bytes=10-", 100, unsatisfiable), 10u);
  EXPECT_FALSE(unsatisfiable);
  EXPECT_FALSE(file_transfer::parse_range("bytes=0-", 0, unsatisfiable));
  EXPECT_FALSE(unsatisfiable);
  EXPECT_FALSE(file_transfer::parse_range("bytes=100-", 100, unsatisfiable));
  EXPECT_TRUE(unsatisfiable);
  EXPECT_FALSE(file_transfer::parse_range("bytes=1-5", 100, unsatisfiable));
  EXPECT_FALSE(unsatisfiable);
  EXPECT_FALSE(file_transfer::parse_range("bytes=-5", 100, unsatisfiable));
  EXPECT_FALSE(file_transfer::parse_range("items=1-", 100, unsatisfiable));
  EXPECT_FALSE(file_transfer::parse_range("bytes=1-,5-", 100, unsatisfiable));
}

TEST_F(FileTransfer, OpensFilesOnlyWhileUnchanged) {
  const auto result = file_transfer::register_paths({ utf8(root / "a.txt"), utf8(root / "dir") }, "send");
  ASSERT_TRUE(result.offer);
  const auto &id = result.offer->id;
  EXPECT_EQ(result.offer->source, "send");

  {
    auto opened = file_transfer::open_entry(id, "0");
    ASSERT_TRUE(opened.file.valid()) << opened.error;
    EXPECT_EQ(opened.file.size(), 5u);
  }

  EXPECT_EQ(file_transfer::open_entry(id, "1").error, "not_found");  // a folder
  EXPECT_EQ(file_transfer::open_entry(id, "99").error, "not_found");
  EXPECT_EQ(file_transfer::open_entry(id, "x").error, "not_found");
  EXPECT_EQ(file_transfer::open_entry(std::string(64, '0'), "0").error, "not_found");

  write(root / "a.txt", "hello, world");
  EXPECT_EQ(file_transfer::open_entry(id, "0").error, "changed");
  fs::remove(root / "a.txt");
  EXPECT_EQ(file_transfer::open_entry(id, "0").error, "gone");
}

TEST_F(FileTransfer, AnotherFileOfTheSameSizeIsNotServed) {
  const auto result = file_transfer::register_paths({ utf8(root / "a.txt") }, "clipboard");
  ASSERT_TRUE(result.offer) << result.error;
  const auto &id = result.offer->id;
  ASSERT_TRUE(file_transfer::open_entry(id, "0").file.valid());

  // New contents in place, same size: the last write time moves.
  write(root / "a.txt", "HELLO");
  fs::last_write_time(root / "a.txt", fs::last_write_time(root / "a.txt") + std::chrono::seconds(10));
  EXPECT_EQ(file_transfer::open_entry(id, "0").error, "changed");

  // Another file put in its place, same size and time: a different file id.
  const auto again = file_transfer::register_paths({ utf8(root / "a.txt") }, "clipboard");
  ASSERT_TRUE(again.offer) << again.error;
  const auto time = fs::last_write_time(root / "a.txt");
  write(root / "spare.txt", "WORLD");
  fs::last_write_time(root / "spare.txt", time);
  fs::rename(root / "spare.txt", root / "a.txt");
  EXPECT_EQ(file_transfer::open_entry(again.offer->id, "0").error, "changed");
}

TEST_F(FileTransfer, LinksSwappedInAfterListingAreNotFollowed) {
  fs::create_directories(root / "selected");
  fs::create_directories(root / "outside");
  write(root / "selected" / "a.txt", "PUBLIC");
  write(root / "outside" / "a.txt", "SECRET");

  const auto file = file_transfer::register_paths({ utf8(root / "selected" / "a.txt") }, "clipboard");
  const auto folder = file_transfer::register_paths({ utf8(root / "selected") }, "clipboard");
  ASSERT_TRUE(file.offer) << file.error;
  ASSERT_TRUE(folder.offer) << folder.error;
  ASSERT_EQ(folder.offer->entries.size(), 2u);
  ASSERT_TRUE(file_transfer::open_entry(file.offer->id, "0").file.valid());

  // Creating links needs a privilege on Windows that CI may not have.
  std::error_code ec;
  fs::create_symlink(root / "outside" / "a.txt", root / "link.txt", ec);
  if (ec) GTEST_SKIP() << "cannot create symbolic links here: " << ec.message();

  // A selected path that is itself a link is refused like the links below a folder.
  EXPECT_EQ(file_transfer::register_paths({ utf8(root / "link.txt") }, "clipboard").error, "unsupported");
  fs::create_directory_symlink(root / "outside", root / "outside_link", ec);
  ASSERT_FALSE(ec) << ec.message();
  EXPECT_EQ(file_transfer::register_paths({ utf8(root / "outside_link") }, "clipboard").error, "unsupported");

  // The listed file replaced with a link to another file of the same size.
  fs::remove(root / "selected" / "a.txt");
  fs::create_symlink(root / "outside" / "a.txt", root / "selected" / "a.txt");
  auto opened = file_transfer::open_entry(file.offer->id, "0");
  EXPECT_FALSE(opened.file.valid());
  EXPECT_TRUE(opened.error == "changed" || opened.error == "gone") << opened.error;
  EXPECT_NE(opened.status, 200);

  // The listed folder moved away and a link to another folder put in its place.
  fs::remove(root / "selected" / "a.txt");
  write(root / "selected" / "a.txt", "PUBLIC");
  const auto fresh = file_transfer::register_paths({ utf8(root / "selected") }, "clipboard");
  ASSERT_TRUE(fresh.offer) << fresh.error;
  fs::rename(root / "selected", root / "moved");
  fs::create_directory_symlink(root / "outside", root / "selected");
  opened = file_transfer::open_entry(fresh.offer->id, "1");
  EXPECT_FALSE(opened.file.valid());
  EXPECT_EQ(opened.error, "changed");
  EXPECT_EQ(opened.status, 409);
}

TEST_F(FileTransfer, OldestOfferIsDroppedPastTheLimit) {
  std::vector<std::string> ids;
  for (std::size_t i = 0; i <= file_transfer::kMaxOffers; ++i) {
    ids.push_back(file_transfer::register_paths({ utf8(root / "a.txt") }, "clipboard").offer->id);
  }
  EXPECT_EQ(file_transfer::open_entry(ids.front(), "0").error, "not_found");
  EXPECT_TRUE(file_transfer::open_entry(ids.back(), "0").file.valid());
}

TEST_F(FileTransfer, RegisterResponseFollowsTheClipboardSetting) {
  const auto body = nlohmann::json { { "paths", { utf8(root / "a.txt") } } }.dump();
  auto ok = file_transfer_http::make_register_response(body);
  EXPECT_EQ(ok.status, web::StatusCode::ok);
  EXPECT_EQ(nlohmann::json::parse(ok.body)["source"], "clipboard");

  // The first agent release sent a single "path".
  auto legacy = file_transfer_http::make_register_response(nlohmann::json { { "path", utf8(root / "a.txt") } }.dump());
  EXPECT_EQ(legacy.status, web::StatusCode::ok);
  const auto legacy_offer = nlohmann::json::parse(legacy.body);
  EXPECT_EQ(legacy_offer["source"], "send");
  // The first agent release parses these fields of the answer.
  for (const auto *field : { "id", "name", "size", "mime", "download_url", "expires_in", "type" }) EXPECT_TRUE(legacy_offer.contains(field)) << field;

  EXPECT_EQ(file_transfer_http::make_register_response("{").status, web::StatusCode::bad_request);
  EXPECT_EQ(file_transfer_http::make_register_response(R"({"paths":[1]})").status, web::StatusCode::bad_request);
  EXPECT_EQ(file_transfer_http::make_register_response(nlohmann::json { { "paths", { utf8(root / "nope") } } }.dump()).status, web::StatusCode::not_found);

  config::input.clipboard_sync = false;
  EXPECT_EQ(file_transfer_http::make_register_response(body).status, web::StatusCode::forbidden);
}

TEST_F(FileTransfer, DownloadAnswers) {
  const auto offer = file_transfer::register_paths({ utf8(root / "dir") }, "clipboard").offer;
  ASSERT_TRUE(offer);
  std::size_t file_index = 0;
  for (std::size_t i = 0; i < offer->entries.size(); ++i) {
    if (offer->entries[i].path == "dir/b.bin") file_index = i;
  }
  const auto index = std::to_string(file_index);

  EXPECT_EQ(download(offer->id, index), "<file>");
  EXPECT_EQ(download(offer->id, index, { { "Range", "bytes=10-" } }), "<file>");
  const auto past = download(offer->id, index, { { "Range", "bytes=1000-" } });
  EXPECT_NE(past.find("416"), std::string::npos);
  EXPECT_NE(past.find("bytes */1000"), std::string::npos);
  EXPECT_NE(download(offer->id, "0").find("404"), std::string::npos);  // the folder itself
  EXPECT_NE(download(offer->id, "").find("404"), std::string::npos);  // the single-file route, for a folder
  const auto one = file_transfer::register_paths({ utf8(root / "a.txt") }, "send").offer;
  EXPECT_EQ(download(one->id, ""), "<file>");
  EXPECT_NE(download(std::string(64, '0'), index).find("404"), std::string::npos);

  config::input.clipboard_sync = false;
  EXPECT_NE(download(offer->id, index).find("403"), std::string::npos);
}

namespace {
  /// One GET over plain HTTP to a real listener; returns the raw response.
  std::string
  raw_get(unsigned short port, const std::string &path, const std::string &extra_headers = {}) {
    boost::asio::io_context io;
    boost::asio::ip::tcp::socket socket(io);
    socket.connect({ boost::asio::ip::make_address("127.0.0.1"), port });
    const std::string request = "GET " + path + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n" + extra_headers + "\r\n";
    boost::asio::write(socket, boost::asio::buffer(request));
    std::string response;
    std::array<char, 65536> buffer {};
    boost::system::error_code error;
    do {
      const auto size = socket.read_some(boost::asio::buffer(buffer), error);
      response.append(buffer.data(), size);
    } while (!error);
    return response;
  }

  /// A GET whose reader takes its time: `pause` after every `step` bytes.
  std::string
  slow_get(unsigned short port, const std::string &path, std::size_t step, std::chrono::milliseconds pause) {
    boost::asio::io_context io;
    boost::asio::ip::tcp::socket socket(io);
    socket.connect({ boost::asio::ip::make_address("127.0.0.1"), port });
    // A small receive window, so the server can only send as fast as this reads.
    socket.set_option(boost::asio::socket_base::receive_buffer_size(64 * 1024));
    const std::string request = "GET " + path + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    boost::asio::write(socket, boost::asio::buffer(request));
    std::string response;
    std::vector<char> buffer(step);
    boost::system::error_code error;
    do {
      const auto size = boost::asio::read(socket, boost::asio::buffer(buffer), error);
      response.append(buffer.data(), size);
      std::this_thread::sleep_for(pause);
    } while (!error);
    return response;
  }

  std::string
  body_of(const std::string &response) {
    const auto end = response.find("\r\n\r\n");
    return end == std::string::npos ? std::string {} : response.substr(end + 4);
  }
}  // namespace

TEST_F(FileTransfer, ServesTheBytesOverARealListener) {
  std::string content(300000, '\0');
  for (std::size_t i = 0; i < content.size(); ++i) content[i] = static_cast<char>((i * 7) & 0xFF);
  write(root / "big.bin", content);
  const auto offer = file_transfer::register_paths({ utf8(root / "big.bin") }, "clipboard").offer;
  ASSERT_TRUE(offer);

  web::Server<web::HTTP> server;
  file_transfer_http::register_paired_routes(server);
  server.config.address = "127.0.0.1";
  server.config.port = 0;
  std::promise<unsigned short> ready;
  auto bound = ready.get_future();
  std::thread listener([&] {
    try {
      server.start([&](unsigned short port) { ready.set_value(port); });
    }
    catch (...) {
      ready.set_exception(std::current_exception());
    }
  });
  // Stop and join on every way out, a failed assertion included.
  struct stop_t {
    web::Server<web::HTTP> &server;
    std::thread &listener;
    ~stop_t() {
      server.stop();
      if (listener.joinable()) listener.join();
    }
  } stop { server, listener };
  ASSERT_EQ(bound.wait_for(std::chrono::seconds(10)), std::future_status::ready);
  const auto port = bound.get();
  const auto path = "/api/v1/file-transfer/" + offer->id + "/0";

  const auto whole = raw_get(port, path);
  EXPECT_TRUE(whole.starts_with("HTTP/1.1 200")) << whole.substr(0, 200);
  EXPECT_NE(whole.find("Accept-Ranges: bytes"), std::string::npos);
  EXPECT_EQ(body_of(whole), content);

  const auto tail = raw_get(port, path, "Range: bytes=123456-\r\n");
  EXPECT_TRUE(tail.starts_with("HTTP/1.1 206")) << tail.substr(0, 200);
  EXPECT_NE(tail.find("Content-Range: bytes 123456-299999/300000"), std::string::npos);
  EXPECT_EQ(body_of(tail), content.substr(123456));

  // The first version's single-file route, the download_url of an offer of one file.
  const auto single = raw_get(port, "/api/v1/file-transfer/" + offer->id);
  EXPECT_TRUE(single.starts_with("HTTP/1.1 200")) << single.substr(0, 200);
  EXPECT_EQ(body_of(single), content);

  const auto closed_range = raw_get(port, path, "Range: bytes=0-9\r\n");
  EXPECT_TRUE(closed_range.starts_with("HTTP/1.1 200"));
  EXPECT_EQ(body_of(closed_range), content);
}

TEST_F(FileTransfer, ADownloadSlowerThanTheContentTimeoutStillCompletes) {
  // 8 MiB read 256 KiB every 100 ms: over 3 s, against a 1 s content timeout. Each
  // piece that leaves restarts the timeout, so only a stalled download is cut off.
  std::string content(8 * 1024 * 1024, '\0');
  for (std::size_t i = 0; i < content.size(); ++i) content[i] = static_cast<char>((i * 13) & 0xFF);
  write(root / "slow.bin", content);
  const auto offer = file_transfer::register_paths({ utf8(root / "slow.bin") }, "clipboard").offer;
  ASSERT_TRUE(offer);

  web::Server<web::HTTP> server;
  file_transfer_http::register_paired_routes(server);
  server.config.address = "127.0.0.1";
  server.config.port = 0;
  server.config.timeout_content = 1;
  std::promise<unsigned short> ready;
  auto bound = ready.get_future();
  std::thread listener([&] {
    try {
      server.start([&](unsigned short port) { ready.set_value(port); });
    }
    catch (...) {
      ready.set_exception(std::current_exception());
    }
  });
  struct stop_t {
    web::Server<web::HTTP> &server;
    std::thread &listener;
    ~stop_t() {
      server.stop();
      if (listener.joinable()) listener.join();
    }
  } stop { server, listener };
  ASSERT_EQ(bound.wait_for(std::chrono::seconds(10)), std::future_status::ready);

  const auto started = std::chrono::steady_clock::now();
  const auto response = slow_get(bound.get(), "/api/v1/file-transfer/" + offer->id + "/0", 256 * 1024, std::chrono::milliseconds(100));
  EXPECT_GT(std::chrono::steady_clock::now() - started, std::chrono::seconds(2));
  EXPECT_TRUE(response.starts_with("HTTP/1.1 200")) << response.substr(0, 200);
  EXPECT_EQ(body_of(response).size(), content.size());
  EXPECT_TRUE(body_of(response) == content);
}
