#include "src/sparxie/platform.h"
#include "src/sparxie/http_body_reader.h"
#include "src/sparxie/webp_decode_policy.h"
#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <algorithm>
  #include <chrono>
  #include <cstring>
  #include <cwctype>
  #include <limits>
  #include <new>
  #include <set>
  #include <sstream>
  #include <thread>
  #include <objbase.h>
  #include <shlobj.h>
  #include <tlhelp32.h>
  #include <vector>
  #include <wincodec.h>
  #include <windows.h>
  #include <winhttp.h>
  #include <src/webp/decode.h>
namespace sparxie {
  namespace {
    constexpr std::size_t kMaxDecodedPixels = 40'000'000;
    std::wstring
    widen(std::string_view text) {
      if (text.empty()) return {};
      const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
      std::wstring out(size > 0 ? static_cast<std::size_t>(size) : 0, wchar_t(0));
      if (size > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
      return out;
    }
    std::string
    narrow(std::wstring_view text) {
      if (text.empty()) return {};
      const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
      std::string out(size > 0 ? static_cast<std::size_t>(size) : 0, char(0));
      if (size > 0) WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
      return out;
    }
    // The hive of the person the host works for. Opened while impersonating that person, so a service
    // running as SYSTEM reads their HoYoPlay and game keys and not its own.
    struct UserHive {
      HKEY key = nullptr;
      UserHive() {
        host_as_user([this] {
          if (RegOpenCurrentUser(KEY_READ | KEY_WRITE, &key) != ERROR_SUCCESS) key = nullptr;
        });
      }
      ~UserHive() {
        if (key) RegCloseKey(key);
      }
      UserHive(const UserHive &) = delete;
      UserHive &
      operator=(const UserHive &) = delete;
      bool
      ok() const { return key != nullptr; }
    };
    class WinRegistry: public Registry {
    public:
      RegValue
      get(std::string_view key, std::string_view name) const override {
        const std::wstring wkey = widen(key);
        const std::wstring wname = widen(name);
        DWORD type = 0;
        DWORD bytes = 0;
        const DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_DWORD | RRF_RT_REG_BINARY;
        UserHive hive;
        if (!hive.ok()) return {};
        if (RegGetValueW(hive.key, wkey.c_str(), wname.c_str(), flags, &type, nullptr, &bytes) != ERROR_SUCCESS || bytes == 0) return {};
        std::vector<std::uint8_t> buffer(bytes);
        if (RegGetValueW(hive.key, wkey.c_str(), wname.c_str(), flags, &type, buffer.data(), &bytes) != ERROR_SUCCESS) return {};
        RegValue value;
        if (type == REG_DWORD && bytes >= sizeof(DWORD)) {
          value.kind = RegValue::Kind::dword;
          std::memcpy(&value.dword, buffer.data(), sizeof(DWORD));
        }
        else if (type == REG_SZ || type == REG_EXPAND_SZ) {
          value.kind = RegValue::Kind::text;
          const auto chars = bytes / sizeof(wchar_t);
          value.text = narrow(std::wstring_view(reinterpret_cast<const wchar_t *>(buffer.data()), chars));
          while (!value.text.empty() && value.text.back() == char(0)) value.text.pop_back();
        }
        else if (type == REG_BINARY) {
          value.kind = RegValue::Kind::binary;
          value.bytes.assign(buffer.begin(), buffer.begin() + bytes);
        }
        return value;
      }
      std::vector<std::string>
      subkeys(std::string_view key) const override {
        std::vector<std::string> names;
        UserHive hive;
        if (!hive.ok()) return names;
        HKEY handle = nullptr;
        if (RegOpenKeyExW(hive.key, widen(key).c_str(), 0, KEY_READ, &handle) != ERROR_SUCCESS) return names;
        DWORD index = 0;
        wchar_t name[256] {};
        DWORD size = 256;
        while (RegEnumKeyExW(handle, index++, name, &size, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
          names.push_back(narrow(name));
          size = 256;
        }
        RegCloseKey(handle);
        return names;
      }
      bool
      set_dword(std::string_view key, std::string_view name, std::uint32_t stored) override {
        UserHive hive;
        if (!hive.ok()) return false;
        HKEY handle = nullptr;
        if (RegCreateKeyExW(hive.key, widen(key).c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &handle, nullptr) != ERROR_SUCCESS) return false;
        const DWORD value = stored;
        const LONG rc = RegSetValueExW(handle, widen(name).c_str(), 0, REG_DWORD, reinterpret_cast<const BYTE *>(&value), sizeof(value));
        RegCloseKey(handle);
        return rc == ERROR_SUCCESS;
      }
      bool
      set_binary(std::string_view key, std::string_view name, const std::vector<std::uint8_t> &bytes) override {
        UserHive hive;
        if (!hive.ok()) return false;
        HKEY handle = nullptr;
        if (RegCreateKeyExW(hive.key, widen(key).c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &handle, nullptr) != ERROR_SUCCESS) return false;
        const LONG rc = RegSetValueExW(handle, widen(name).c_str(), 0, REG_BINARY, bytes.empty() ? nullptr : bytes.data(), static_cast<DWORD>(bytes.size()));
        RegCloseKey(handle);
        return rc == ERROR_SUCCESS;
      }
      bool
      remove(std::string_view key, std::string_view name) override {
        UserHive hive;
        if (!hive.ok()) return false;
        HKEY handle = nullptr;
        if (RegOpenKeyExW(hive.key, widen(key).c_str(), 0, KEY_SET_VALUE, &handle) != ERROR_SUCCESS) return false;
        const LONG rc = RegDeleteValueW(handle, widen(name).c_str());
        RegCloseKey(handle);
        return rc == ERROR_SUCCESS;
      }
      bool
      set_text(std::string_view key, std::string_view name, std::string_view text) override {
        UserHive hive;
        if (!hive.ok()) return false;
        HKEY handle = nullptr;
        if (RegCreateKeyExW(hive.key, widen(key).c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &handle, nullptr) != ERROR_SUCCESS) return false;
        const std::wstring wide = widen(text);
        const auto *bytes = reinterpret_cast<const BYTE *>(wide.c_str());
        const DWORD size = static_cast<DWORD>((wide.size() + 1) * sizeof(wchar_t));
        const LONG rc = RegSetValueExW(handle, widen(name).c_str(), 0, REG_SZ, bytes, size);
        RegCloseKey(handle);
        return rc == ERROR_SUCCESS;
      }
    };
    struct ComInit {
      bool own = false;
      ComInit() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        own = SUCCEEDED(hr);
      }
      ~ComInit() {
        if (own) CoUninitialize();
      }
    };
  }  // namespace
  Registry &
  host_registry() {
    static WinRegistry registry;
    return registry;
  }
  bool
  host_process_running(const std::vector<std::string> &names) {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry {};
    entry.dwSize = sizeof(entry);
    bool found = false;
    if (Process32FirstW(snapshot, &entry)) {
      do {
        const std::string exe = narrow(entry.szExeFile);
        for (const auto &name : names)
          if (ascii_lower(exe) == ascii_lower(name)) found = true;
      } while (!found && Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return found;
  }
  int
  host_raise_game_priority(const fs::path &exe, std::chrono::milliseconds wait) {
    // the same file, whatever the slashes and the case
    auto key = [](std::wstring text) {
      for (auto &c : text) {
        if (c == L'/') c = L'\\';
        c = static_cast<wchar_t>(std::towlower(c));
      }
      return text;
    };
    const std::wstring want = key(exe.wstring());
    const std::wstring name = key(exe.filename().wstring());
    if (want.empty() || name.empty()) return 0;
    const auto start = std::chrono::steady_clock::now();
    const auto deadline = start + wait;
    std::chrono::steady_clock::time_point stop = deadline;
    std::set<DWORD> raised;
    for (;;) {
      const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
      if (snapshot != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W entry {};
        entry.dwSize = sizeof(entry);
        if (Process32FirstW(snapshot, &entry)) {
          do {
            if (key(entry.szExeFile) != name) continue;
            const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION, FALSE, entry.th32ProcessID);
            if (!process) continue;
            wchar_t image[MAX_PATH * 2] = {};
            DWORD size = static_cast<DWORD>(sizeof(image) / sizeof(image[0]));
            if (QueryFullProcessImageNameW(process, 0, image, &size) && key(std::wstring(image, size)) == want) {
              const DWORD current = GetPriorityClass(process);
              if (current == NORMAL_PRIORITY_CLASS || current == BELOW_NORMAL_PRIORITY_CLASS || current == IDLE_PRIORITY_CLASS) {
                if (SetPriorityClass(process, ABOVE_NORMAL_PRIORITY_CLASS)) raised.insert(entry.th32ProcessID);
              }
              else if (current == ABOVE_NORMAL_PRIORITY_CLASS || current == HIGH_PRIORITY_CLASS) {
                raised.insert(entry.th32ProcessID);
              }
              if (!raised.empty() && stop == deadline) stop = std::min(deadline, std::chrono::steady_clock::now() + std::chrono::seconds(20));
            }
            CloseHandle(process);
          } while (Process32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
      }
      if (std::chrono::steady_clock::now() >= stop) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    return static_cast<int>(raised.size());
  }
  std::vector<BrowseEntry>
  host_list_roots() {
    std::vector<BrowseEntry> roots { { "/", "/", "drive", false } };
    // Removable and hand-mounted volumes, the way the Windows half lists drives: every mount point below /media, /run/media or /mnt, read from the kernel's own
    // mount table (/proc/self/mountinfo, field 5) so nested per-user mounts and fstab bind mounts are both covered.
    static const std::string bases[] { "/media/", "/run/media/", "/mnt/" };
    std::set<std::string> seen { "/" };
    std::istringstream table(read_small_file("/proc/self/mountinfo", 1u << 20));
    for (std::string line; std::getline(table, line);) {
      std::istringstream fields(line);
      std::vector<std::string> parts;
      for (std::string field; fields >> field;) parts.push_back(field);
      if (parts.size() < 5) continue;
      // Field 5 is the mount point (fields 1-4 are ids, parent, dev and root). mountinfo escapes a space as \\040.
      std::string path = parts[4];
      std::string decoded;
      for (std::size_t i = 0; i < path.size(); ++i) {
        if (path[i] == '\\' && i + 3 < path.size() && std::isdigit(static_cast<unsigned char>(path[i + 1]))) {
          decoded.push_back(static_cast<char>(std::stoi(path.substr(i + 1, 3), nullptr, 8)));
          i += 3;
        }
        else {
          decoded.push_back(path[i]);
        }
      }
      const bool under_base = std::any_of(std::begin(bases), std::end(bases), [&decoded](const std::string &base) {
        return decoded.rfind(base, 0) == 0 && decoded.size() > base.size();
      });
      if (!under_base) continue;
      const fs::path mount(decoded);
      const std::string name = mount.filename().string();
      if (name.empty()) continue;
      if (seen.insert(mount.lexically_normal().string()).second) roots.push_back({ name, mount.lexically_normal().string(), "drive", false });
    }
    return roots;
  }
  std::optional<std::string>
  host_http_get(const std::string &url, const std::function<bool()> &cancelled) {
    return http_request(L"GET", url, nullptr, cancelled);
  }

  std::optional<std::string>
  host_http_post_json(const std::string &url, const std::string &json_body, const std::function<bool()> &cancelled) {
    return http_request(L"POST", url, &json_body, cancelled);
  }
  Rgba
  decode_image_wic(std::string_view bytes, std::string *diagnostic, bool *component_init_failed) {
    Rgba image;
    if (component_init_failed) {
      *component_init_failed = false;
    }
    if (diagnostic) {
      diagnostic->clear();
    }
    if (bytes.empty()) {
      return image;
    }
    if (bytes.size() > std::numeric_limits<DWORD>::max()) {
      if (diagnostic) {
        *diagnostic = "WIC input exceeds the stream size limit";
      }
      return image;
    }
    ComInit com;
    auto failed = [diagnostic](const char *stage, HRESULT hr) {
      if (diagnostic) {
        std::ostringstream text;
        text << stage << " failed (HRESULT 0x" << std::hex << static_cast<unsigned long>(hr) << ')';
        *diagnostic = text.str();
      }
    };
    IWICImagingFactory *factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
      failed("CoCreateInstance", hr);
      return image;
    }
    IWICStream *stream = nullptr;
    hr = factory->CreateStream(&stream);
    if (FAILED(hr)) {
      factory->Release();
      failed("CreateStream", hr);
      return image;
    }
    hr = stream->InitializeFromMemory(reinterpret_cast<BYTE *>(const_cast<char *>(bytes.data())), static_cast<DWORD>(bytes.size()));
    if (FAILED(hr)) {
      if (stream) {
        stream->Release();
      }
      factory->Release();
      failed("InitializeFromMemory", hr);
      return image;
    }
    IWICBitmapDecoder *decoder = nullptr;
    hr = factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder);
    if (component_init_failed && hr == WINCODEC_ERR_COMPONENTINITIALIZEFAILURE) {
      *component_init_failed = true;
    }
    IWICBitmapFrameDecode *frame = nullptr;
    IWICFormatConverter *converter = nullptr;
    const char *stage = "CreateDecoderFromStream";
    if (SUCCEEDED(hr)) {
      stage = "GetFrame";
      hr = decoder->GetFrame(0, &frame);
    }
    if (SUCCEEDED(hr)) {
      stage = "CreateFormatConverter";
      hr = factory->CreateFormatConverter(&converter);
    }
    if (SUCCEEDED(hr)) {
      stage = "Initialize converter";
      hr = converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.f, WICBitmapPaletteTypeCustom);
    }
    if (SUCCEEDED(hr)) {
      UINT width = 0, height = 0;
      stage = "GetSize";
      hr = converter->GetSize(&width, &height);
      if (SUCCEEDED(hr) && (width == 0 || height == 0 ||
          static_cast<std::uint64_t>(width) * height > kMaxDecodedPixels)) {
        stage = "GetSize (invalid or oversized image)";
        hr = E_FAIL;
      }
      if (SUCCEEDED(hr)) {
        try {
          image.px.resize(static_cast<std::size_t>(width) * height * 4);
          image.w = static_cast<int>(width);
          image.h = static_cast<int>(height);
          // A failed pixel copy is a failed decode, never a picture of zeros.
          stage = "CopyPixels";
          hr = converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(image.px.size()), image.px.data());
          if (FAILED(hr)) {
            image = Rgba {};
          }
        }
        catch (const std::bad_alloc &) {
          image = Rgba {};
          stage = "Allocating image pixels";
          hr = E_OUTOFMEMORY;
        }
      }
    }
    if (converter) {
      converter->Release();
    }
    if (frame) {
      frame->Release();
    }
    if (decoder) {
      decoder->Release();
    }
    stream->Release();
    factory->Release();
    if (FAILED(hr)) {
      failed(stage, hr);
    }
    return image;
  }
  Rgba
  host_decode_webp(std::string_view bytes) {
    Rgba image;
    if (bytes.empty()) {
      return image;
    }
    int width = 0;
    int height = 0;
    const auto *data = reinterpret_cast<const std::uint8_t *>(bytes.data());
    if (!WebPGetInfo(data, bytes.size(), &width, &height) || width <= 0 || height <= 0 ||
        static_cast<std::uint64_t>(width) * height > kMaxDecodedPixels) {
      return image;
    }
    image.w = width;
    image.h = height;
    try {
      image.px.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
    }
    catch (const std::bad_alloc &) {
      return {};
    }
    if (!WebPDecodeRGBAInto(data, bytes.size(), image.px.data(), image.px.size(), width * 4)) {
      return {};
    }
    return image;
  }
  Rgba
  host_decode_image(std::string_view bytes, std::string *diagnostic) {
    static WebpDecodePolicy policy;
    const bool is_webp = bytes.size() >= 12 && bytes.compare(0, 4, "RIFF") == 0 && bytes.compare(8, 4, "WEBP") == 0;
    return policy.decode(is_webp, diagnostic,
      [bytes](std::string *error, bool *component_init_failed) { return decode_image_wic(bytes, error, component_init_failed); },
      [bytes] { return host_decode_webp(bytes); });
  }
  fs::path
  host_program_data() {
    // The documented folder id, not a hard-coded path: the drive can differ.
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &path)) || !path) return {};
    std::wstring text(path);
    CoTaskMemFree(path);
    return fs::path(text);
  }

  std::vector<fs::path>
  host_uninstall_locations(const std::vector<std::string> &key_names) {
    std::vector<fs::path> out;
    static const wchar_t *value = L"InstallLocation";
    for (const std::string &name : key_names) {
      const std::wstring key = widen("SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\") + widen(name);
      // A machine-wide launcher install writes HKLM (the launcher is a 32-bit
      // program, so its key sits in the 32-bit view), a per-user install
      // writes the signed-in person's HKCU.
      UserHive hive;
      const struct {
        HKEY root;
        DWORD view;
      } views[] = {
        { HKEY_LOCAL_MACHINE, RRF_SUBKEY_WOW6432KEY },
        { HKEY_LOCAL_MACHINE, RRF_SUBKEY_WOW6464KEY },
        { hive.ok() ? hive.key : nullptr, 0 },
      };
      for (const auto &candidate : views) {
        if (!candidate.root) continue;
        wchar_t text[MAX_PATH] {};
        DWORD bytes = sizeof(text);
        if (RegGetValueW(candidate.root, key.c_str(), value, RRF_RT_REG_SZ | candidate.view, nullptr, text, &bytes) == ERROR_SUCCESS && text[0]) {
          out.push_back(fs::path(narrow(text)));
          break;
        }
      }
    }
    return out;
  }
}  // namespace sparxie
#else
  #include <algorithm>
  #include <cctype>
  #include <cerrno>
  #include <fstream>
  #include <mutex>
  #include <new>
  #include <ostream>
  #include <set>
  #include <sstream>
  #include <string>
  #include <system_error>
  #include <thread>
  #include <curl/curl.h>
  #include <sys/resource.h>
  #if defined(SUNSHINE_HAVE_LIBWEBP)
    #include <webp/decode.h>
  #endif
namespace sparxie {
  namespace {
    constexpr std::size_t kMaxDecodedPixels = 40'000'000;
    // One HTTPS round trip of the art refresh, bounded the way the Windows half bounds its WinHTTP request: a 200 answer only, gzip/deflate answered decoded, at most
    // kMaxBody bytes and a total deadline (libcurl applies the low-speed/connect budgets on top of it).
    constexpr std::size_t kMaxBody = 32u * 1024u * 1024u;
    constexpr long kHttpConnectTimeout = 8;
    constexpr long kHttpTotalTimeout = 60;

    std::string
    lower(std::string text) {
      std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return text;
    }

    // Reads a small text file (a /proc entry); empty when it cannot be read.
    std::string
    read_small_file(const fs::path &path, std::size_t limit = 4096) {
      std::ifstream file(path, std::ios::binary);
      if (!file) return {};
      std::string text(limit, '\0');
      file.read(text.data(), static_cast<std::streamsize>(limit));
      text.resize(static_cast<std::size_t>(file.gcount()));
      while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
      return text;
    }

    // The image name a process was started from, lowercase: the kernel's comm entry (truncated to 15 characters) or the target of /proc/<pid>/exe when it can be read.
    std::vector<std::string>
    process_image_names(const fs::path &proc_entry) {
      std::vector<std::string> names;
      std::string comm = read_small_file(proc_entry / "comm");
      if (!comm.empty()) names.push_back(lower(comm));
      std::error_code ec;
      const fs::path exe = fs::read_symlink(proc_entry / "exe", ec);
      if (!ec && !exe.empty()) names.push_back(lower(exe.filename().string()));
      return names;
    }

    // Every pid whose image is one of `names`. Windows compares image base names the same way; the kernel truncates comm to 15 characters, so a longer wanted name
    // matches its truncation.
    std::vector<int>
    matching_pids(const std::set<std::string> &names) {
      std::vector<int> pids;
      std::error_code ec;
      for (const auto &entry : fs::directory_iterator("/proc", ec)) {
        if (ec) break;
        const std::string name = entry.path().filename().string();
        if (name.empty() || !std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) continue;
        for (const std::string &image : process_image_names(entry.path())) {
          bool hit = names.count(image) != 0;
          if (!hit && image.size() == 15) {
            for (const std::string &wanted : names) {
              if (wanted.size() > 15 && wanted.compare(0, 15, image) == 0) {
                hit = true;
                break;
              }
            }
          }
          if (hit) {
            pids.push_back(std::stoi(name));
            break;
          }
        }
      }
      return pids;
    }

    struct HttpContext {
      std::string body;
      bool overflow = false;
      const std::function<bool()> &cancelled;
    };

    std::size_t
    http_write(char *data, std::size_t size, std::size_t count, void *userdata) {
      auto &context = *static_cast<HttpContext *>(userdata);
      const std::size_t bytes = size * count;
      if (bytes > kMaxBody - context.body.size()) {
        context.overflow = true;
        return 0;
      }
      try {
        context.body.append(data, bytes);
      }
      catch (const std::bad_alloc &) {
        context.overflow = true;
        return 0;
      }
      return bytes;
    }

    int
    http_progress(void *userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
      auto &context = *static_cast<HttpContext *>(userdata);
      return (context.cancelled && context.cancelled()) ? 1 : 0;
    }

    std::optional<std::string>
    http_request(bool post, const std::string &url, const std::string *json_body, const std::function<bool()> &cancelled) {
      // HTTPS only, like the Windows half: a launcher's art never travels in the clear.
      if (url.rfind("https://", 0) != 0) return std::nullopt;
      if (cancelled && cancelled()) return std::nullopt;
      static std::once_flag once;
      std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
      CURL *curl = curl_easy_init();
      if (!curl) return std::nullopt;
      HttpContext context { {}, false, cancelled };
      curl_slist *headers = nullptr;
      if (json_body) headers = curl_slist_append(headers, "Content-Type: application/json");
      curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
      curl_easy_setopt(curl, CURLOPT_USERAGENT, "foundation-art/1");
      curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
      curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
      // "" asks for every encoding libcurl was built with (gzip/deflate/br) and decodes the answer.
      curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
      curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
      curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, kHttpConnectTimeout);
      curl_easy_setopt(curl, CURLOPT_TIMEOUT, kHttpTotalTimeout);
      curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
      curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
      curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, http_write);
      curl_easy_setopt(curl, CURLOPT_WRITEDATA, &context);
      curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
      curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, http_progress);
      curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &context);
      if (post) curl_easy_setopt(curl, CURLOPT_POST, 1L);
      if (json_body) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body->data());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(json_body->size()));
      }
      if (headers) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
      const CURLcode result = curl_easy_perform(curl);
      long status = 0;
      curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
      if (headers) curl_slist_free_all(headers);
      curl_easy_cleanup(curl);
      if (result != CURLE_OK || status != 200 || context.overflow) return std::nullopt;
      if (cancelled && cancelled()) return std::nullopt;
      return std::move(context.body);
    }
  }  // namespace

  Registry &
  host_registry() {
    static MemoryRegistry registry;
    return registry;
  }
  bool
  host_process_running(const std::vector<std::string> &names) {
    std::set<std::string> wanted;
    for (const std::string &name : names) {
      const std::string image = lower(fs::path(name).filename().string());
      if (!image.empty()) wanted.insert(image);
    }
    if (wanted.empty()) return false;
    return !matching_pids(wanted).empty();
  }
  int
  host_raise_game_priority(const fs::path &exe, std::chrono::milliseconds wait) {
    const std::string image = lower(exe.filename().string());
    if (image.empty()) return 0;
    const std::set<std::string> wanted { image };
    constexpr auto kWatchAfterFirst = std::chrono::seconds(20);
    constexpr auto kPollStep = std::chrono::milliseconds(100);
    const auto start = std::chrono::steady_clock::now();
    const auto wait_until = start + wait;
    std::set<int> raised;
    std::optional<std::chrono::steady_clock::time_point> first_raised;
    const auto deadline = [&] {
      if (!first_raised) return wait_until;
      return *first_raised + kWatchAfterFirst;
    };
    while (true) {
      for (const int pid : matching_pids(wanted)) {
        if (raised.count(pid) != 0) continue;
        errno = 0;
        const int current = getpriority(PRIO_PROCESS, static_cast<id_t>(pid));
        // A class already above the default is left alone, as on Windows.
        if (current != -1 || errno == 0) {
          if (current < 0) continue;
        }
        if (setpriority(PRIO_PROCESS, static_cast<id_t>(pid), -5) == 0) {
          raised.insert(pid);
          if (!first_raised) first_raised = std::chrono::steady_clock::now();
        }
      }
      if (std::chrono::steady_clock::now() >= deadline()) break;
      std::this_thread::sleep_for(kPollStep);
    }
    return static_cast<int>(raised.size());
  }
  std::vector<BrowseEntry>
  host_list_roots() {
    std::vector<BrowseEntry> roots { { "/", "/", "drive", false } };
    // Removable and hand-mounted volumes, the way the Windows half lists drives:
    // the user's own mounts under /media, /run/media and /mnt, each once.
    static const fs::path bases[] { "/media", "/run/media", "/mnt" };
    std::set<std::string> seen { "/" };
    for (const fs::path &base : bases) {
      std::error_code ec;
      if (!fs::is_directory(base, ec)) continue;
      for (const auto &mount : fs::directory_iterator(base, ec)) {
        if (ec) break;
        // /media and /run/media nest per user (/media/<user>/<volume>): descend one level so the volumes themselves are listed.
        const fs::path candidate = mount.path();
        std::error_code mount_ec;
        if (mount.is_directory(mount_ec) && !fs::is_empty(candidate, mount_ec) && !fs::exists(candidate / ".." / ".." / ".." / "proc", mount_ec)) {
          // A mount point with content is a volume; the parent of nested per-user
          // directories usually only holds those directories.
        }
        const std::string path = candidate.lexically_normal().string();
        if (path.empty() || path == "/") continue;
        const std::string name = candidate.filename().string();
        if (name.empty()) continue;
        // One level of nesting for the per-user directories.
        bool nested = false;
        std::error_code sub_ec;
        for (const auto &child : fs::directory_iterator(candidate, sub_ec)) {
          if (sub_ec) break;
          if (child.is_directory(sub_ec) && !fs::is_empty(child.path(), sub_ec)) {
            const std::string child_path = child.path().lexically_normal().string();
            if (seen.insert(child_path).second) roots.push_back({ child.path().filename().string(), child_path, "drive", false });
          }
        }
        if (!nested && seen.insert(path).second) roots.push_back({ name, path, "drive", false });
      }
    }
    return roots;
  }
  std::optional<std::string>
  host_http_get(const std::string &url, const std::function<bool()> &cancelled) {
    return http_request(false, url, nullptr, cancelled);
  }
  std::optional<std::string>
  host_http_post_json(const std::string &url, const std::string &json_body, const std::function<bool()> &cancelled) {
    return http_request(true, url, &json_body, cancelled);
  }
  Rgba
  host_decode_webp(std::string_view bytes) {
  #if defined(SUNSHINE_HAVE_LIBWEBP)
    Rgba image;
    if (bytes.empty()) return image;
    int width = 0;
    int height = 0;
    const auto *data = reinterpret_cast<const std::uint8_t *>(bytes.data());
    if (!WebPGetInfo(data, bytes.size(), &width, &height) || width <= 0 || height <= 0 ||
        static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) > kMaxDecodedPixels) {
      return image;
    }
    image.w = width;
    image.h = height;
    try {
      image.px.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
    }
    catch (const std::bad_alloc &) {
      return {};
    }
    if (!WebPDecodeRGBAInto(data, bytes.size(), image.px.data(), image.px.size(), width * 4)) return {};
    return image;
  #else
    (void) bytes;
    return {};
  #endif
  }
  Rgba
  host_decode_image(std::string_view bytes, std::string *diagnostic) {
    if (diagnostic) diagnostic->clear();
    if (bytes.empty()) return {};
    // The Windows half asks the WIC codec and falls back to libwebp; here stb_image decodes everything that is not WebP (it has no WebP support) and libwebp takes
    // the WebP files.
    const bool is_webp = bytes.size() >= 12 && bytes.compare(0, 4, "RIFF") == 0 && bytes.compare(8, 4, "WEBP") == 0;
    Rgba image = is_webp ? host_decode_webp(bytes) : decode_image(reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size());
    if (diagnostic && image.px.empty()) {
      *diagnostic = is_webp ? "libwebp decode failed" : "stb_image decode failed";
    }
    return image;
  }
  fs::path
  host_program_data() { return {}; }
  std::vector<fs::path>
  host_uninstall_locations(const std::vector<std::string> &) { return {}; }
}  // namespace sparxie
#endif
namespace sparxie {
  namespace {
    UserRunner &
    user_runner() {
      static UserRunner runner;
      return runner;
    }
  }  // namespace
  void
  set_user_runner(UserRunner runner) { user_runner() = std::move(runner); }
  bool
  host_as_user(const UserCall &call) {
    if (UserRunner &runner = user_runner(); runner) return runner(call);
    call();
    return true;
  }
}  // namespace sparxie
