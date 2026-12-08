// Standalone Windows codec/transport experiment. One frame in flight, IPv4 loopback only.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <mmsystem.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <pyrowave.h>
#include <pyrowave_progressive.h>
#include <SvtJpegxsDec.h>
#include <SvtJpegxsEnc.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <future>
#include <latch>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

using Clock = std::chrono::steady_clock;
using Bytes = std::span<const uint8_t>;
constexpr int width = 3840, height = 2160;
constexpr size_t payload = 1344;
constexpr uint32_t budget = width * height / 16; // 0.5 coded bits per luma pixel
constexpr unsigned warmup = 8;
constexpr int major = SVT_JPEGXS_API_VER_MAJOR, minor = SVT_JPEGXS_API_VER_MINOR;

void require(bool ok, const char *what) {
  if (!ok) throw std::runtime_error(what);
}
void check(int code, const char *what) {
  if (code != 0) throw std::runtime_error(std::string(what) + " error " + std::to_string(code));
}
double ms(Clock::time_point begin, Clock::time_point end) {
  return std::chrono::duration<double, std::milli>(end - begin).count();
}

struct Image {
  unsigned phase_id = 0;
  std::array<std::vector<uint8_t>, 3> planes;
  Image() {
    for (int c = 0; c < 3; ++c) planes[c].resize(c ? width * height / 4 : width * height);
  }
  void draw(int phase) {
    phase_id = phase;
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        unsigned u = x + phase * 11, v = y + phase * 3;
        // Panning tiles, a smooth ramp, and fine contrasting strokes on a fixed panel.
        int light = ((u / 67 ^ v / 47) & 1) * 51 + ((u + v / 2) & 127);
        if (x < 920 && y < 540) light = ((x % 17 < 2 || y % 23 < 2) ? 186 : 24);
        planes[0][y * width + x] = static_cast<uint8_t>(16 + light);
      }
    }
    for (int y = 0; y < height / 2; ++y) {
      for (int x = 0; x < width / 2; ++x) {
        planes[1][y * (width / 2) + x] = 80 + ((x / 9 + y / 7 + phase) & 63);
        planes[2][y * (width / 2) + x] = 96 + ((x / 8 + y / 11 + phase) & 63);
      }
    }
  }
  pyrowave_cpu_buffer pyro() {
    pyrowave_cpu_buffer buf{};
    buf.width = width; buf.height = height; buf.format = PYROWAVE_CPU_BUFFER_FORMAT_YUV420P;
    for (int c = 0; c < 3; ++c) {
      buf.data[c] = planes[c].data();
      buf.row_stride_in_bytes[c] = c ? width / 2 : width;
      buf.plane_size_in_bytes[c] = planes[c].size();
    }
    return buf;
  }
  svt_jpeg_xs_image_buffer_t xs() {
    svt_jpeg_xs_image_buffer_t buf{};
    for (int c = 0; c < 3; ++c) {
      buf.data_yuv[c] = planes[c].data();
      buf.stride[c] = c ? width / 2 : width;
      buf.alloc_size[c] = static_cast<uint32_t>(planes[c].size());
    }
    return buf;
  }
};

struct ResidentInput {
  Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context;
  Microsoft::WRL::ComPtr<ID3D11Fence> fence;
  pyrowave_sync_object timeline{};
  struct Surface {
    std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, 3> textures;
    std::array<pyrowave_image, 3> imported{};
    std::array<pyrowave_gpu_external_reference, 3> refs{};
    pyrowave_gpu_buffers views{};
  };
  std::array<Surface, 4> surfaces{};
  uint64_t signal = 0;

  void init(pyrowave_device &device, std::array<Image, 4> &inputs) {
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> d3d;
    ComPtr<ID3D11DeviceContext> immediate;
    check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
          D3D11_SDK_VERSION, &d3d, nullptr, &immediate), "D3D11 device");
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    check(d3d.As(&dxgi), "DXGI device");
    check(dxgi->GetAdapter(&adapter), "DXGI adapter");
    check(adapter->GetDesc(&desc), "adapter description");
    pyrowave_luid luid{};
    std::memcpy(luid.luid, &desc.AdapterLuid, sizeof(luid.luid));
    check(pyrowave_create_device_by_compat(0, 0, nullptr, nullptr, &luid,
          VK_QUEUE_GLOBAL_PRIORITY_MEDIUM, &device), "matching Vulkan device");

    ComPtr<ID3D11Device5> d3d5;
    check(d3d.As(&d3d5), "D3D11 fence device");
    check(immediate.As(&context), "D3D11 fence context");
    check(d3d5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence)), "create fence");
    HANDLE handle{};
    check(fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &handle), "share fence");
    pyrowave_sync_object_create_info sync{device, reinterpret_cast<uintptr_t>(handle),
      VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    const auto imported = pyrowave_sync_object_create(&sync, &timeline);
    if (imported != PYROWAVE_SUCCESS) CloseHandle(handle);
    check(imported, "import shared fence");
    for (size_t i = 0; i < surfaces.size(); ++i) {
      auto &s = surfaces[i];
      for (size_t c = 0; c < 3; ++c) {
        D3D11_TEXTURE2D_DESC t{};
        t.Width = c ? width / 2 : width;
        t.Height = c ? height / 2 : height;
        t.MipLevels = t.ArraySize = t.SampleDesc.Count = 1;
        t.Format = DXGI_FORMAT_R8_UNORM;
        t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        t.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        D3D11_SUBRESOURCE_DATA initial{inputs[i].planes[c].data(), t.Width, 0};
        check(d3d->CreateTexture2D(&t, &initial, &s.textures[c]), "YUV plane");
        ComPtr<IDXGIResource1> resource;
        check(s.textures[c].As(&resource), "shareable texture");
        check(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
                                           nullptr, &handle), "share plane");
        VkImageCreateInfo vk{};
        vk.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        vk.imageType = VK_IMAGE_TYPE_2D;
        vk.format = VK_FORMAT_R8_UNORM;
        vk.extent = {t.Width, t.Height, 1};
        vk.mipLevels = vk.arrayLayers = 1;
        vk.samples = VK_SAMPLE_COUNT_1_BIT;
        vk.tiling = VK_IMAGE_TILING_OPTIMAL;
        vk.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        pyrowave_image_create_info info{device, reinterpret_cast<uintptr_t>(handle),
                                       VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &vk};
        const auto result = pyrowave_image_create(&info, &s.imported[c]);
        if (result != PYROWAVE_SUCCESS) CloseHandle(handle);
        check(result, "import plane");
        s.refs[c] = {s.imported[c], VK_QUEUE_FAMILY_EXTERNAL};
        check(pyrowave_image_get_image_view(s.imported[c], VK_IMAGE_ASPECT_COLOR_BIT,
                                            VK_IMAGE_USAGE_SAMPLED_BIT, &s.views.planes[c]), "plane view");
      }
    }
  }
  void encode(pyrowave_encoder enc, size_t phase, const pyrowave_rate_control &rc, bool progressive) {
    auto &s = surfaces.at(phase);
    const auto acquire_value = ++signal;
    const auto release_value = ++signal;
    check(context->Signal(fence.Get(), acquire_value), "signal producer fence");
    context->Flush();
    const auto semaphore = pyrowave_sync_object_get_semaphore(timeline);
    pyrowave_gpu_sync_operation acquire{s.refs.data(), 3, {semaphore, acquire_value}};
    pyrowave_gpu_sync_operation release{s.refs.data(), 3, {semaphore, release_value}};
    auto submit = progressive ? pyrowave_encoder_encode_gpu_progressive : pyrowave_encoder_encode_gpu;
    check(submit(enc, &acquire, &release, &s.views, &rc), "Pyro GPU input");
    if (!progressive) wait();
  }
  void wait() { check(pyrowave_sync_object_cpu_wait(timeline, signal, 1'000'000'000), "GPU encode fence"); }
  ~ResidentInput() {
    for (auto &s : surfaces) for (auto image : s.imported) if (image) pyrowave_image_destroy(image);
    if (timeline) pyrowave_sync_object_destroy(timeline);
  }
};

struct Pyro {
  std::unique_ptr<ResidentInput> resident;
  pyrowave_device device{};
  pyrowave_encoder enc{};
  pyrowave_decoder dec{};
  std::vector<uint8_t> stream = std::vector<uint8_t>(16 * 1024 * 1024);
  std::vector<pyrowave_packet> packets;
  std::string mode;
  std::vector<uint8_t> received;
  unsigned early = 0, observed = 0;
  bool progressive() const { return mode == "pyro-progressive" || mode == "pyro-verify"; }
  Pyro(const std::string &name, std::array<Image, 4> &inputs): mode(name) {
    received.reserve(stream.size());
    if (mode != "pyro-host") {
      resident = std::make_unique<ResidentInput>();
      resident->init(device, inputs);
    } else {
      check(pyrowave_create_default_device(&device), "Vulkan device");
    }
    pyrowave_encoder_create_info e{device, width, height, PYROWAVE_CHROMA_SUBSAMPLING_420};
    check(pyrowave_encoder_create(&e, &enc), "Pyro encoder");
    pyrowave_decoder_create_info d{device, width, height, PYROWAVE_CHROMA_SUBSAMPLING_420, false};
    check(pyrowave_decoder_create(&d, &dec), "Pyro decoder");
  }
  ~Pyro() {
    pyrowave_decoder_destroy(dec);
    pyrowave_encoder_destroy(enc);
    resident.reset();
    pyrowave_device_destroy(device);
  }
  template<class Emit> void encode(Image &img, Emit emit) {
    pyrowave_rate_control rc{budget};
    if (mode == "pyro-verify") rc.maximum_bitstream_size = budget / (1 + img.phase_id);
    if (resident) {
      resident->encode(enc, img.phase_id, rc, progressive());
    } else {
      auto in = img.pyro();
      check(pyrowave_encoder_encode_cpu(enc, &in, &rc), "Pyro host input");
    }
    if (progressive()) {
      size_t prefix = 0, total = 0, suffix = 0;
      check(pyrowave_encoder_read_prefix(enc, stream.data(), stream.size(), &prefix, &total), "native prefix");
      require(prefix >= 8 && prefix <= total, "invalid prefix length");
      // Sample the real external completion fence immediately after the first picture send.
      const auto lead = std::min(prefix, payload);
      emit(Bytes(stream).first(lead), lead > 8, lead == total);
      const bool still_encoding = resident->fence->GetCompletedValue() < resident->signal;
      if (observed++ >= warmup) early += still_encoding;
      if (lead < prefix) emit(Bytes(stream).subspan(lead, prefix - lead), true, prefix == total);
      check(pyrowave_encoder_read_detail(enc, stream.data() + prefix, stream.size() - prefix, &suffix), "native suffix");
      resident->wait();
      require(prefix + suffix == total, "wrong promised frame size");
      if (mode == "pyro-verify") {
        size_t count = 0, written = 0;
        check(pyrowave_encoder_compute_num_packets(enc, payload, &count), "reference packet count");
        packets.resize(count);
        std::vector<uint8_t> reference(stream.size());
        check(pyrowave_encoder_packetize(enc, packets.data(), payload, &written, reference.data(), reference.size()), "reference packetize");
        require(count != 0 && written == count && packets.back().offset + packets.back().size == total &&
                std::memcmp(stream.data(), reference.data(), total) == 0, "native bitstream changed");
      }
      if (suffix) emit(Bytes(stream).subspan(prefix, suffix), true, true);
      return;
    }
    size_t count = 0, written = 0;
    check(pyrowave_encoder_compute_num_packets(enc, payload, &count), "Pyro count");
    packets.resize(count);
    check(pyrowave_encoder_packetize(enc, packets.data(), payload, &written, stream.data(), stream.size()), "Pyro packetize");
    require(written == count && count != 0, "Pyro count mismatch");
    if (mode == "pyro-whole") {
      size_t length = 0;
      for (const auto &p : packets) {
        require(p.offset == length && p.size <= stream.size() - length, "invalid native packet");
        length += p.size;
      }
      emit(Bytes(stream).first(length), true, true);
      return;
    }
    for (size_t i = 0; i < written; ++i) {
      auto p = packets[i];
      require(p.offset <= stream.size() && p.size <= stream.size() - p.offset && p.size <= payload, "Pyro packet bounds");
      emit(Bytes(stream).subspan(p.offset, p.size), i != 0 || p.size > 8, i + 1 == written);
    }
  }
  void ingest(uint8_t *data, size_t size, bool last, Image &) {
    if (progressive() || mode == "pyro-whole") {
      received.insert(received.end(), data, data + size);
      if (!last) return;
      data = received.data();
      size = received.size();
    }
    check(pyrowave_decoder_push_packet(dec, data, size), "Pyro push");
    if (last) received.clear();
    if (last) require(pyrowave_decoder_decode_is_ready(dec, false), "incomplete Pyro frame");
  }
  void finish(Image &img) {
    auto out = img.pyro();
    check(pyrowave_decoder_decode_cpu_buffer_synchronous(dec, &out), "Pyro decode");
  }
};

struct JpegXs {
  svt_jpeg_xs_encoder_api_t enc{};
  svt_jpeg_xs_decoder_api_t dec{};
  std::vector<uint8_t> stream;
  bool hold;
  JpegXs(bool hold_frame, Image &initial): hold(hold_frame) {
    check(svt_jpeg_xs_encoder_load_default_parameters(major, minor, &enc), "XS defaults");
    enc.source_width = width; enc.source_height = height; enc.input_bit_depth = 8;
    enc.colour_format = COLOUR_FORMAT_PLANAR_YUV420;
    enc.bpp_numerator = 1; enc.bpp_denominator = 2;
    enc.threads_num = 8; enc.cpu_profile = 0; enc.slice_height = 16; enc.slice_packetization_mode = 1;
    enc.verbose = 0;
    svt_jpeg_xs_image_config_t cfg{};
    uint32_t capacity = 0;
    check(svt_jpeg_xs_encoder_get_image_config(major, minor, &enc, &cfg, &capacity), "XS buffer size");
    stream.resize(capacity);
    check(svt_jpeg_xs_encoder_init(major, minor, &enc), "XS encoder init");
    std::vector<uint8_t> first;
    encode(initial, [&](Bytes bytes, bool, bool) { first.insert(first.end(), bytes.begin(), bytes.end()); });
    dec.use_cpu_flags = CPU_FLAGS_ALL; dec.threads_num = 8; dec.packetization_mode = 1;
    check(svt_jpeg_xs_decoder_init(major, minor, &dec, first.data(), first.size(), &cfg), "XS decoder init");
    require(cfg.width == width && cfg.height == height && cfg.format == COLOUR_FORMAT_PLANAR_YUV420, "XS format mismatch");
  }
  ~JpegXs() {
    svt_jpeg_xs_decoder_close(&dec);
    svt_jpeg_xs_encoder_close(&enc);
  }
  template<class Emit> void encode(Image &img, Emit emit) {
    svt_jpeg_xs_frame_t in{};
    in.image = img.xs();
    in.bitstream.buffer = stream.data();
    in.bitstream.allocation_size = static_cast<uint32_t>(stream.size());
    check(svt_jpeg_xs_encoder_send_picture(&enc, &in, 1), "XS submit");
    // All slices borrow the same application-owned frame buffer until the next submission.
    std::array<Bytes, 1 + height / 16> parts{};
    size_t n = 0;
    for (;;) {
      svt_jpeg_xs_frame_t out{};
      check(svt_jpeg_xs_encoder_get_packet(&enc, &out, 1), "XS get slice");
      const bool last = out.bitstream.last_packet_in_frame != 0;
      require(n < parts.size() && out.bitstream.used_size != 0, "XS unexpected slice");
      parts[n++] = Bytes(out.bitstream.buffer, out.bitstream.used_size);
      if (!hold) emit(parts[n-1], n > 1, last);
      if (last) break;
    }
    require(n == parts.size(), "XS missing slice");
    if (hold) for (size_t i = 0; i < n; ++i) emit(parts[i], i > 0, i + 1 == n);
  }
  void ingest(uint8_t *data, size_t size, bool last, Image &img) {
    svt_jpeg_xs_frame_t input{};
    input.image = img.xs();
    input.bitstream.buffer = data;
    input.bitstream.used_size = static_cast<uint32_t>(size);
    uint32_t used = 0;
    const auto result = svt_jpeg_xs_decoder_send_packet(&dec, &input, &used);
    require(used == size && result == (last ? SvtJxsErrorNone : SvtJxsErrorDecoderBitstreamTooShort), "XS packet rejected");
  }
  void finish(Image &) {
    svt_jpeg_xs_frame_t out{};
    check(svt_jpeg_xs_decoder_get_frame(&dec, &out, 1), "XS decode");
  }
};

struct Loopback {
  SOCKET tx{}, rx{};
  Loopback() {
    WSADATA wsa{};
    check(WSAStartup(MAKEWORD(2, 2), &wsa), "WSAStartup");
    tx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    rx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    require(tx != INVALID_SOCKET && rx != INVALID_SOCKET, "UDP socket");
    int buffer = 4 * 1024 * 1024, timeout = 3000;
    check(setsockopt(rx, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&buffer), sizeof(buffer)), "receive buffer");
    check(setsockopt(rx, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&timeout), sizeof(timeout)), "receive timeout");
    sockaddr_in addr{};
    addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof(addr);
    check(bind(rx, reinterpret_cast<sockaddr*>(&addr), len), "bind loopback");
    check(getsockname(rx, reinterpret_cast<sockaddr*>(&addr), &len), "getsockname");
    check(connect(tx, reinterpret_cast<sockaddr*>(&addr), len), "connect loopback");
  }
  ~Loopback() { closesocket(tx); closesocket(rx); WSACleanup(); }
};

template<class Codec>
void run(Codec &codec, const std::string &mode, int count, std::array<Image, 4> &inputs, bool paced) {
  Loopback net;
  Image output;
  std::puts("mode,frame,source_slot,first_picture_send_ms,complete_input_ms,decoded_ms,source_to_decode_ms,codec_bytes,datagrams,luma_psnr_db,luma_hash");
  const auto interval = std::chrono::nanoseconds(1'000'000'000 / 120);
  Clock::time_point epoch{};
  int next_slot = 0;
  for (int frame = 0; frame < count + static_cast<int>(warmup); ++frame) {
    int slot = frame - static_cast<int>(warmup);
    Clock::time_point source_time{};
    if (paced && slot >= 0) {
      if (next_slot >= count) break;
      if (next_slot == 0) epoch = Clock::now();
      auto target = epoch + next_slot * interval;
      std::this_thread::sleep_until(target - std::chrono::milliseconds(1));
      while (Clock::now() < target) std::this_thread::yield();
      slot = static_cast<int>((Clock::now() - epoch) / interval);
      if (slot >= count) break;
      source_time = epoch + slot * interval;
      next_slot = slot + 1;
    }
    auto &input = inputs[slot < 0 ? frame % inputs.size() : slot % inputs.size()];
    size_t tx_bytes = 0;
    uint32_t tx_packets = 0;
    std::latch listening(1);
    auto receiver = std::async(std::launch::async, [&] {
      listening.count_down();
      uint32_t seq = 0;
      size_t bytes = 0;
      for (;;) {
        std::array<uint8_t, payload + 4> buf;
        int length = recv(net.rx, reinterpret_cast<char*>(buf.data()), buf.size(), 0);
        require(length > 4, "missing UDP datagram");
        uint32_t tag;
        std::memcpy(&tag, buf.data(), 4);
        tag = ntohl(tag);
        require((tag >> 1) == seq++, "UDP sequence gap");
        const bool last = (tag & 1) != 0;
        auto arrived = Clock::now();
        bytes += length - 4;
        codec.ingest(buf.data() + 4, length - 4, last, output);
        if (last) {
          codec.finish(output);
          return std::tuple{arrived, Clock::now(), bytes, seq};
        }
      }
    });
    Clock::time_point first{};
    listening.wait();
    const auto start = Clock::now();
    codec.encode(input, [&](Bytes part, bool picture, bool end) {
      while (!part.empty()) {
        auto chunk = part.first(std::min(part.size(), payload));
        part = part.subspan(chunk.size());
        std::array<uint8_t, payload + 4> buf;
        const auto tag = htonl((tx_packets << 1) | (end && part.empty()));
        std::memcpy(buf.data(), &tag, 4);
        std::memcpy(buf.data() + 4, chunk.data(), chunk.size());
        const int size = static_cast<int>(chunk.size() + 4);
        require(send(net.tx, reinterpret_cast<const char*>(buf.data()), size, 0) == size, "UDP send failed");
        if (picture && first == Clock::time_point{}) first = Clock::now();
        tx_bytes += chunk.size();
        ++tx_packets;
      }
    });
    const auto [complete, decoded, rx_bytes, rx_packets] = receiver.get();
    require(tx_bytes == rx_bytes && tx_packets == rx_packets && first != Clock::time_point{}, "frame transport mismatch");
    if (frame < static_cast<int>(warmup)) continue;
    uint64_t err = 0;
    uint32_t hash = 2166136261u;
    // In paced runs, avoid a full-frame post-measurement scan delaying the next source slot.
    const size_t stride = paced ? 509 : 1;
    size_t samples = 0;
    for (size_t i = 0; i < output.planes[0].size(); i += stride) {
      const auto y = output.planes[0][i];
      const int diff = y - input.planes[0][i];
      err += diff * diff;
      hash = (hash ^ y) * 16777619u;
      ++samples;
    }
    double psnr = 10 * std::log10(255. * 255. * samples / static_cast<double>(err));
    require(psnr > 10, "decoded image mismatch");
    std::printf("%s,%d,%d,%.4f,%.4f,%.4f,%.4f,%zu,%u,%.2f,%08x\n", mode.c_str(), frame - warmup, slot,
                ms(start, first), ms(start, complete), ms(start, decoded), paced ? ms(source_time, decoded) : -1.,
                tx_bytes, tx_packets, psnr, hash);
  }
}

int main(int argc, char **argv) {
  try {
    require(argc == 3 || (argc == 4 && std::string(argv[3]) == "paced"),
            "usage: probe <xs-stream|xs-hold|pyro-host|pyro-gpu|pyro-whole|pyro-progressive|pyro-verify> <frames or 120 Hz slots> [paced]");
    bool paced = argc == 4;
    if (paced) check(timeBeginPeriod(1), "1 ms timer");
    std::string mode = argv[1];
    int count = std::stoi(argv[2]);
    require(count > 0 && count <= 10000, "invalid frame count");
    std::array<Image, 4> images;
    for (int i = 0; i < 4; ++i) images[i].draw(i);
    if (mode == "pyro-verify") {
      // Exercise a low-entropy frame and a changing budget on the same GPU buffers.
      for (size_t p = 0; p < 3; ++p)
        std::fill(images[0].planes[p].begin(), images[0].planes[p].end(), p ? 128 : 16);
    }
    if (mode == "pyro-gpu" || mode == "pyro-host" || mode == "pyro-whole" || mode == "pyro-progressive" || mode == "pyro-verify") {
      Pyro codec(mode, images);
      run(codec, mode, count, images, paced);
      if (mode == "pyro-progressive")
        std::fprintf(stderr, "first picture sent before release fence: %u/%u\n", codec.early, codec.observed - warmup);
    } else {
      require(mode == "xs-stream" || mode == "xs-hold", "unknown mode");
      JpegXs codec(mode == "xs-hold", images[0]);
      run(codec, mode, count, images, paced);
    }
    if (paced) timeEndPeriod(1);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
}
