#include <gtest/gtest.h>

#ifdef _WIN32

  #include <algorithm>
  #include <array>
  #include <cmath>
  #include <cstdint>
  #include <filesystem>
  #include <fstream>
  #include <iterator>
  #include <string>

  #include <d3d11.h>
  #include <d3dcompiler.h>
  #include <wrl/client.h>

  #include "src/platform/windows/hdr_analysis_input.h"

namespace {
  using Microsoft::WRL::ComPtr;

  class shader_includes_t: public ID3DInclude {
  public:
    HRESULT STDMETHODCALLTYPE
    Open(D3D_INCLUDE_TYPE, LPCSTR name, LPCVOID, LPCVOID *data, UINT *size) override {
      std::ifstream file(std::filesystem::path(SUNSHINE_SHADERS_DIR) / name, std::ios::binary);
      if (!file) return E_FAIL;
      const std::string source { std::istreambuf_iterator<char>(file), {} };
      auto copy = new char[source.size()];
      source.copy(copy, source.size());
      *data = copy;
      *size = static_cast<UINT>(source.size());
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE
    Close(LPCVOID data) override {
      delete[] static_cast<const char *>(data);
      return S_OK;
    }
  };

  // Decode the shader result back to display luminance, independently of the
  // production shader implementation. Neutral patches need no gamut conversion.
  double
  decode_nits(double signal, bool hlg, double peak, double gamma) {
    if (hlg) {
      const double scene = signal <= 0.5 ? signal * signal / 3.0 :
                                           (std::exp((signal - 0.55991073) / 0.17883277) + 0.28466892) / 12.0;
      return peak * std::pow(scene, gamma);
    }
    const double p = std::pow(signal, 32.0 / 2523.0);
    return 10000.0 * std::pow(std::max(p - 3424.0 / 4096.0, 0.0) /
                                (2413.0 / 128.0 - 2392.0 / 128.0 * p),
                       16384.0 / 2610.0);
  }

  void
  check_luminance(bool hlg, float peak, float gamma) {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ASSERT_HRESULT_SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
      nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));

    const std::string source = std::string("#include \"include/") +
                               (hlg ? "convert_hybrid_log_gamma_base.hlsl" : "convert_perceptual_quantizer_base.hlsl") + "\"\n" + R"(
RWStructuredBuffer<float4> output : register(u0);
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    static const float nits[8] = {0, 50, 80, 100, 200, 400, 600, 1000};
    output[id.x] = float4(CONVERT_FUNCTION((nits[id.x] / 80.0).xxx), 1.0);
}
)";
    shader_includes_t includes;
    ComPtr<ID3DBlob> bytecode;
    ComPtr<ID3DBlob> errors;
    const auto compiled = D3DCompile(source.data(), source.size(), nullptr, nullptr, &includes,
      "main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &bytecode, &errors);
    ASSERT_HRESULT_SUCCEEDED(compiled) << (errors ? static_cast<const char *>(errors->GetBufferPointer()) : "");
    ComPtr<ID3D11ComputeShader> shader;
    ASSERT_HRESULT_SUCCEEDED(device->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader));

    D3D11_BUFFER_DESC desc {};
    desc.ByteWidth = 8 * 4 * sizeof(float);
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    desc.StructureByteStride = 4 * sizeof(float);
    ComPtr<ID3D11Buffer> output;
    ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&desc, nullptr, &output));
    ComPtr<ID3D11UnorderedAccessView> uav;
    ASSERT_HRESULT_SUCCEEDED(device->CreateUnorderedAccessView(output.Get(), nullptr, &uav));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    desc.StructureByteStride = 0;
    ComPtr<ID3D11Buffer> readback;
    ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&desc, nullptr, &readback));

    // Native HDR ignores the shared buffer's SDR output primaries.
    struct alignas(16) EncodingParams {
      float peak_nits;
      float system_gamma;
      uint32_t sdr_primaries;
    };
    for (const uint32_t primaries : { 0u, 1u, 6u, 9u }) {
      const EncodingParams params { peak, gamma, primaries };
      D3D11_BUFFER_DESC cb_desc {};
      cb_desc.ByteWidth = sizeof(params);
      cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      const D3D11_SUBRESOURCE_DATA initial { &params, 0, 0 };
      ComPtr<ID3D11Buffer> cbuffer;
      ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&cb_desc, &initial, &cbuffer));
      context->CSSetShader(shader.Get(), nullptr, 0);
      context->CSSetConstantBuffers(3, 1, cbuffer.GetAddressOf());
      context->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
      context->Dispatch(1, 1, 1);
      ID3D11UnorderedAccessView *null_uav = nullptr;
      context->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
      context->CopyResource(readback.Get(), output.Get());

      D3D11_MAPPED_SUBRESOURCE mapped {};
      ASSERT_HRESULT_SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
      const auto pixels = static_cast<const float *>(mapped.pData);
      constexpr std::array<double, 8> nits { 0, 50, 80, 100, 200, 400, 600, 1000 };
      for (size_t i = 0; i < nits.size(); ++i) {
        for (size_t channel = 0; channel < 3; ++channel) {
          EXPECT_NEAR(decode_nits(pixels[i * 4 + channel], hlg, peak, gamma), nits[i], 0.1)
            << "patch=" << nits[i] << ", channel=" << channel << ", SDR primaries=" << primaries;
        }
      }
      context->Unmap(readback.Get(), 0);
    }
  }

  TEST(HdrEncoding, PqPreservesAbsoluteLuminanceWithoutWhiteGain) {
    check_luminance(false, 10000.0f, 1.0f);
  }

  TEST(HdrEncoding, HlgPreservesLuminanceWithReferenceDisplayParameters) {
    check_luminance(true, 1000.0f, 1.2f);
  }

  TEST(HdrEncoding, HlgPreservesLuminanceWithNonReferenceDisplayParameters) {
    check_luminance(true, 4000.0f, 1.48119f);
  }

  TEST(HdrEncoding, MethodBScRgbPatchesToLimitedRangeNv12) {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ASSERT_HRESULT_SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
      nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
    const auto path = std::filesystem::path(SUNSHINE_SHADERS_DIR) / "convert_yuv420_nv12_cs_linear.hlsl";
    ComPtr<ID3DBlob> bytecode, errors;
    ASSERT_HRESULT_SUCCEEDED(D3DCompileFromFile(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main_cs", "cs_5_0",
      D3DCOMPILE_ENABLE_STRICTNESS, 0, &bytecode, &errors))
      << (errors ? static_cast<const char *>(errors->GetBufferPointer()) : "");
    ComPtr<ID3D11ComputeShader> shader;
    ASSERT_HRESULT_SUCCEEDED(device->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader));

    // Independently calculated via XYZ -> Yu'v', tone mapping of Y, a
    // constant-hue ICtCp gamut boundary search, and inverse BT.1886.
    struct Patch {
      std::array<uint16_t, 3> half_rgb;
      std::array<int, 3> yuv;
    };
    constexpr std::array<Patch, 16> patches {{
      { { 0, 0, 0 }, { 16, 128, 128 } },
      { { 0x3400, 0x3400, 0x3400 }, { 104, 128, 128 } }, // 20 nits
      { { 0x3800, 0x3800, 0x3800 }, { 128, 128, 128 } }, // 40
      { { 0x3c00, 0x3c00, 0x3c00 }, { 158, 128, 128 } }, // 80
      { { 0x4100, 0x4100, 0x4100 }, { 203, 128, 128 } }, // 200
      { { 0x4113, 0x4113, 0x4113 }, { 204, 128, 128 } }, // 203 (rounded to FP16)
      { { 0x4500, 0x4500, 0x4500 }, { 220, 128, 128 } }, // 400
      { { 0x4a40, 0x4a40, 0x4a40 }, { 235, 128, 128 } }, // 1000
      { { 0x5240, 0x5240, 0x5240 }, { 235, 128, 128 } }, // 4000
      { { 0x3c00, 0, 0 }, { 50, 109, 209 } },
      { { 0, 0x3c00, 0 }, { 120, 71, 60 } },
      { { 0, 0, 0x3c00 }, { 28, 215, 120 } },
      { { 0x4000, 0x3a00, 0x3400 }, { 153, 97, 163 } }, // warm, in gamut
      { { 0x4000, 0xb000, 0xa800 }, { 56, 110, 222 } }, // outside BT.709
      { { 0xb600, 0x3e00, 0xb000 }, { 134, 82, 51 } },
      { { 0x4900, 0x3c00, 0x4500 }, { 214, 131, 142 } }, // bright magenta
    }};
    constexpr int width = patches.size() * 4;
    std::array<std::array<uint16_t, 4>, width * 2> pixels;
    for (size_t i = 0; i < pixels.size(); ++i) {
      const auto &rgb = patches[(i % width) / 4].half_rgb;
      pixels[i] = { rgb[0], rgb[1], rgb[2], 0x3c00 };
    }
    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = width;
    desc.Height = 2;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA input { pixels.data(), desc.Width * 8, 0 };
    ComPtr<ID3D11Texture2D> src, y, uv, staging, uv_staging;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> y_uav, uv_uav;
    ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&desc, &input, &src));
    ASSERT_HRESULT_SUCCEEDED(device->CreateShaderResourceView(src.Get(), nullptr, &srv));
    desc.Format = DXGI_FORMAT_R8_UNORM;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &y));
    ASSERT_HRESULT_SUCCEEDED(device->CreateUnorderedAccessView(y.Get(), nullptr, &y_uav));
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging));
    desc.Width /= 2;
    desc.Height /= 2;
    desc.Format = DXGI_FORMAT_R8G8_UNORM;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.CPUAccessFlags = 0;
    ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &uv));
    ASSERT_HRESULT_SUCCEEDED(device->CreateUnorderedAccessView(uv.Get(), nullptr, &uv_uav));
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &uv_staging));

    auto bind_constants = [&](UINT slot, const auto &values) {
      D3D11_BUFFER_DESC cb {};
      cb.ByteWidth = sizeof(values);
      cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      const D3D11_SUBRESOURCE_DATA data { values.data(), 0, 0 };
      ComPtr<ID3D11Buffer> buffer;
      ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&cb, &data, &buffer));
      context->CSSetConstantBuffers(slot, 1, buffer.GetAddressOf());
    };
    // Same seven colours after conversion to each negotiated set of primaries.
    constexpr std::array<std::array<int, 3>, 7> smpte_c {{
      { 66, 112, 207 }, { 106, 96, 62 }, { 61, 178, 95 }, { 157, 93, 167 },
      { 74, 109, 220 }, { 117, 98, 55 }, { 216, 130, 142 },
    }};
    constexpr std::array<std::array<int, 3>, 7> bt2020 {{
      { 87, 105, 169 }, { 138, 90, 107 }, { 56, 195, 132 }, { 155, 101, 149 },
      { 99, 101, 176 }, { 152, 89, 104 }, { 214, 131, 136 },
    }};
    constexpr std::array<int, 9> sdr_gray { 16, 133, 177, 235, 235, 235, 235, 235, 235 };
    bind_constants(1, std::array<int32_t, 8> { 0, 0, width, 2, width, 2, 0, 0 });
    context->CSSetShader(shader.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 1, srv.GetAddressOf());
    for (const uint32_t primaries : { 1u, 6u, 9u, 0u }) {
      SCOPED_TRACE(primaries);
      const bool hdr_desktop = primaries != 0;
      const float kr = primaries == 6 ? 0.299f : primaries == 9 ? 0.2627f : 0.2126f;
      const float kb = primaries == 6 ? 0.114f : primaries == 9 ? 0.0593f : 0.0722f;
      const float kg = 1.0f - kr - kb;
      bind_constants(0, std::array<float, 16> { kr, kg, kb, 0,
        -0.5f * kr / (1 - kb), -0.5f * kg / (1 - kb), 0.5f, 0,
        0.5f, -0.5f * kg / (1 - kr), -0.5f * kb / (1 - kr), 0,
        219.f / 255, 16.f / 255, 224.f / 255, 128.f / 255 });
      auto expected = patches;
      if (primaries == 6 || primaries == 9) {
        const auto &colors = primaries == 6 ? smpte_c : bt2020;
        for (size_t i = 0; i < colors.size(); ++i) {
          expected[sdr_gray.size() + i].yuv = colors[i];
        }
      }
      if (hdr_desktop) {
        bind_constants(3, std::array<uint32_t, 4> { 0, 0, primaries, 0 });
      } else {
        ID3D11Buffer *unbound = nullptr;
        context->CSSetConstantBuffers(3, 1, &unbound);
      }
      ID3D11UnorderedAccessView *uavs[] { y_uav.Get(), uv_uav.Get() };
      context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
      context->Dispatch(width / 16, 1, 1);
      ID3D11UnorderedAccessView *unbound[2] {};
      context->CSSetUnorderedAccessViews(0, 2, unbound, nullptr);
      context->CopyResource(staging.Get(), y.Get());
      context->CopyResource(uv_staging.Get(), uv.Get());
      D3D11_MAPPED_SUBRESOURCE mapped {};
      ASSERT_HRESULT_SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
      const auto *codes = static_cast<const uint8_t *>(mapped.pData);
      for (size_t i = 0; i < (hdr_desktop ? patches.size() : sdr_gray.size()); ++i) {
        EXPECT_NEAR(codes[i * 4 + 2], hdr_desktop ? expected[i].yuv[0] : sdr_gray[i], 1) << "patch " << i;
      }
      context->Unmap(staging.Get(), 0);
      if (hdr_desktop) {
        ASSERT_HRESULT_SUCCEEDED(context->Map(uv_staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        codes = static_cast<const uint8_t *>(mapped.pData);
        for (size_t i = 0; i < patches.size(); ++i) {
          // The chroma tent at x=4i+2 samples only this patch.
          EXPECT_NEAR(codes[i * 4 + 2], expected[i].yuv[1], 1) << "Cb patch " << i;
          EXPECT_NEAR(codes[i * 4 + 3], expected[i].yuv[2], 1) << "Cr patch " << i;
        }
        context->Unmap(uv_staging.Get(), 0);
      }
    }
  }

  double
  encode_nits(double nits, bool hlg, double peak, double gamma) {
    if (hlg) {
      const double scene = std::pow(nits / peak, 1.0 / gamma);
      return scene <= 1.0 / 12.0 ? std::sqrt(3.0 * scene) :
                                   0.17883277 * std::log(12.0 * scene - 0.28466892) + 0.55991073;
    }
    const double p = std::pow(nits / 10000.0, 2610.0 / 16384.0);
    return std::pow((3424.0 / 4096.0 + (2413.0 / 128.0) * p) /
                      (1.0 + (2392.0 / 128.0) * p),
      2523.0 / 32.0);
  }

  TEST(HdrEncoding, DirectAnalysisRequiresTheCurrentDrawTexture) {
    using platf::dxgi::hdr_analysis_input_e;
    using platf::dxgi::select_hdr_analysis_input;
    ComPtr<ID3D11Device> device;
    ASSERT_HRESULT_SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
      nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr));

    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = 16;
    desc.Height = 8;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> capture, filtered;
    ComPtr<ID3D11ShaderResourceView> capture_srv, filtered_srv;
    ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &capture));
    ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &filtered));
    ASSERT_HRESULT_SUCCEEDED(device->CreateShaderResourceView(capture.Get(), nullptr, &capture_srv));
    ASSERT_HRESULT_SUCCEEDED(device->CreateShaderResourceView(filtered.Get(), nullptr, &filtered_srv));

    EXPECT_EQ(select_hdr_analysis_input(desc, capture.Get(), capture_srv.Get()), hdr_analysis_input_e::direct);
    EXPECT_EQ(select_hdr_analysis_input(desc, filtered.Get(), filtered_srv.Get()), hdr_analysis_input_e::direct);
    // A filter's output can have the same dimensions as the original capture.
    EXPECT_EQ(select_hdr_analysis_input(desc, filtered.Get(), capture_srv.Get()), hdr_analysis_input_e::copy);
    // Analysis deferred past unlock must still make a private copy.
    EXPECT_EQ(select_hdr_analysis_input(desc, capture.Get(), nullptr), hdr_analysis_input_e::copy);

    D3D11_SHADER_RESOURCE_VIEW_DESC array_desc {};
    array_desc.Format = desc.Format;
    array_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    array_desc.Texture2DArray.MipLevels = array_desc.Texture2DArray.ArraySize = 1;
    ComPtr<ID3D11ShaderResourceView> array_srv;
    ASSERT_HRESULT_SUCCEEDED(device->CreateShaderResourceView(capture.Get(), &array_desc, &array_srv));
    EXPECT_EQ(select_hdr_analysis_input(desc, capture.Get(), array_srv.Get()), hdr_analysis_input_e::copy);
  }

  TEST(HdrEncoding, IncompatibleAnalysisInputSkipsBothDirectAndCopy) {
    using platf::dxgi::hdr_analysis_input_e;
    using platf::dxgi::select_hdr_analysis_input;
    ComPtr<ID3D11Device> device;
    ASSERT_HRESULT_SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
      nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr));
    D3D11_TEXTURE2D_DESC expected {};
    expected.Width = 16;
    expected.Height = 8;
    expected.MipLevels = expected.ArraySize = expected.SampleDesc.Count = 1;
    expected.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    expected.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    EXPECT_EQ(select_hdr_analysis_input(expected, nullptr, nullptr), hdr_analysis_input_e::skip);

    auto resized = expected;
    resized.Width /= 2;
    auto wrong_format = expected;
    wrong_format.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    auto mipmapped = expected;
    mipmapped.MipLevels = 2;
    for (const auto &desc : { resized, wrong_format, mipmapped }) {
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11ShaderResourceView> srv;
      ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture));
      ASSERT_HRESULT_SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &srv));
      EXPECT_EQ(select_hdr_analysis_input(expected, texture.Get(), srv.Get()), hdr_analysis_input_e::skip);
      EXPECT_EQ(select_hdr_analysis_input(expected, texture.Get(), nullptr), hdr_analysis_input_e::skip);
    }
  }

  void
  check_vpe_p010_analysis(bool hlg, bool full_range, float peak, float gamma, bool raw_source = false) {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ASSERT_HRESULT_SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
      nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
    ComPtr<ID3DBlob> bytecode, errors;
    const auto path = std::filesystem::path(SUNSHINE_SHADERS_DIR) / "hdr_luminance_analysis_cs.hlsl";
    ASSERT_HRESULT_SUCCEEDED(D3DCompileFromFile(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
      "main_cs", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &bytecode, &errors))
      << (errors ? static_cast<const char *>(errors->GetBufferPointer()) : "");
    ComPtr<ID3D11ComputeShader> shader;
    ASSERT_HRESULT_SUCCEEDED(device->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader));

    // Separate R16/R16G16 textures model P010 plane views on WARP. The active
    // scaled picture is 4x2 at offset (2,2); bright padding must not affect stats.
    std::array<uint16_t, 64> y;
    y.fill(static_cast<uint16_t>((full_range ? 1023 : 940) << 6));
    std::array<uint16_t, 32> uv;
    uv.fill(512 << 6);
    std::array<float, 64 * 4> raw_pixels {};
    const std::array<double, 8> patches { 0, 10, 20, 40, 80, 100, 160, 200 };
    double expected_sum = 0, expected_pq_sum = 0, expected_min = 10000, expected_max = 0;
    for (size_t i = 0; i < patches.size(); ++i) {
      const auto code = static_cast<uint16_t>(std::lround(encode_nits(patches[i], hlg, peak, gamma) *
                                                            (full_range ? 1023 : 876) +
                                                          (full_range ? 0 : 64)));
      y[(2 + i / 4) * 8 + 2 + i % 4] = code << 6;
      const double actual_signal = (code - (full_range ? 0.0 : 64.0)) / (full_range ? 1023.0 : 876.0);
      const double actual_nits = raw_source ? patches[i] : decode_nits(actual_signal, hlg, peak, gamma);
      const size_t raw_index = (i / 4 * 8 + i % 4) * 4;
      for (size_t channel = 0; channel < 3; ++channel) raw_pixels[raw_index + channel] = static_cast<float>(patches[i] / 80.0);
      expected_sum += actual_nits;
      expected_pq_sum += encode_nits(actual_nits, false, 10000, 1);
      expected_min = std::min(expected_min, actual_nits);
      expected_max = std::max(expected_max, actual_nits);
    }
    D3D11_TEXTURE2D_DESC texture_desc {};
    texture_desc.Width = texture_desc.Height = 8;
    texture_desc.MipLevels = texture_desc.ArraySize = texture_desc.SampleDesc.Count = 1;
    texture_desc.Format = raw_source ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R16_UNORM;
    texture_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA y_data { raw_source ? static_cast<const void *>(raw_pixels.data()) : y.data(),
      static_cast<UINT>(raw_source ? 8 * 4 * sizeof(float) : 8 * sizeof(uint16_t)), 0 };
    ComPtr<ID3D11Texture2D> y_texture, uv_texture;
    ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&texture_desc, &y_data, &y_texture));
    texture_desc.Width = texture_desc.Height = 4;
    texture_desc.Format = DXGI_FORMAT_R16G16_UNORM;
    const D3D11_SUBRESOURCE_DATA uv_data { uv.data(), 8 * sizeof(uint16_t), 0 };
    ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&texture_desc, &uv_data, &uv_texture));
    ComPtr<ID3D11ShaderResourceView> y_srv, uv_srv;
    ASSERT_HRESULT_SUCCEEDED(device->CreateShaderResourceView(y_texture.Get(), nullptr, &y_srv));
    ASSERT_HRESULT_SUCCEEDED(device->CreateShaderResourceView(uv_texture.Get(), nullptr, &uv_srv));

    struct GroupResult {
      float minimum, maximum, sum, sum_pq;
      uint32_t count;
    };
    // Exercise both a grid larger than the VPE image and 2x2 source cells.
    const UINT grid_width = raw_source ? 2 : 33;
    const UINT grid_height = raw_source ? 1 : 17;
    const UINT groups_x = (grid_width + 15) / 16, groups_y = (grid_height + 15) / 16;
    const UINT groups = groups_x * groups_y;
    D3D11_BUFFER_DESC buffer_desc {};
    buffer_desc.ByteWidth = groups * sizeof(GroupResult);
    buffer_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    buffer_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    buffer_desc.StructureByteStride = sizeof(GroupResult);
    ComPtr<ID3D11Buffer> group_results, readback, histogram, histogram_readback;
    ComPtr<ID3D11UnorderedAccessView> group_uav, hist_uav;
    ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&buffer_desc, nullptr, &group_results));
    ASSERT_HRESULT_SUCCEEDED(device->CreateUnorderedAccessView(group_results.Get(), nullptr, &group_uav));
    buffer_desc.Usage = D3D11_USAGE_STAGING;
    buffer_desc.BindFlags = buffer_desc.MiscFlags = buffer_desc.StructureByteStride = 0;
    buffer_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&buffer_desc, nullptr, &readback));
    buffer_desc.ByteWidth = 256 * sizeof(uint32_t);
    ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&buffer_desc, nullptr, &histogram_readback));
    buffer_desc.Usage = D3D11_USAGE_DEFAULT;
    buffer_desc.CPUAccessFlags = 0;
    buffer_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&buffer_desc, nullptr, &histogram));
    D3D11_UNORDERED_ACCESS_VIEW_DESC hist_desc {};
    hist_desc.Format = DXGI_FORMAT_R32_UINT;
    hist_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    hist_desc.Buffer.NumElements = 256;
    ASSERT_HRESULT_SUCCEEDED(device->CreateUnorderedAccessView(histogram.Get(), &hist_desc, &hist_uav));
    const UINT zero[4] {};
    context->ClearUnorderedAccessViewUint(hist_uav.Get(), zero);

    struct Parameters {
      uint32_t analysis_width, analysis_height, source_width, source_height, mode;
      float maximum_nits;
      uint32_t offset_x, offset_y;
    } params { grid_width, grid_height, 4, 2, raw_source ? 0u : static_cast<uint32_t>((hlg ? 4 : 2) + full_range), hlg ? peak : 10000.0f,
      raw_source ? 0u : 2u, raw_source ? 0u : 2u };
    buffer_desc = {};
    buffer_desc.ByteWidth = sizeof(params);
    buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA initial { &params, 0, 0 };
    ComPtr<ID3D11Buffer> analysis_params, hdr_params;
    ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&buffer_desc, &initial, &analysis_params));
    const std::array<float, 4> hdr { peak, gamma, 0, 0 };
    buffer_desc.ByteWidth = sizeof(hdr);
    initial.pSysMem = hdr.data();
    ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&buffer_desc, &initial, &hdr_params));
    context->CSSetShader(shader.Get(), nullptr, 0);
    ID3D11ShaderResourceView *srvs[] { y_srv.Get(), uv_srv.Get() };
    ID3D11UnorderedAccessView *uavs[] { group_uav.Get(), hist_uav.Get() };
    context->CSSetShaderResources(0, 2, srvs);
    context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
    context->CSSetConstantBuffers(0, 1, analysis_params.GetAddressOf());
    ID3D11Buffer *bound_hdr_params = hlg ? hdr_params.Get() : nullptr;
    context->CSSetConstantBuffers(3, 1, &bound_hdr_params);
    context->Dispatch(groups_x, groups_y, 1);
    ID3D11UnorderedAccessView *null_uavs[2] {};
    context->CSSetUnorderedAccessViews(0, 2, null_uavs, nullptr);
    context->CopyResource(readback.Get(), group_results.Get());
    context->CopyResource(histogram_readback.Get(), histogram.Get());
    D3D11_MAPPED_SUBRESOURCE mapped {};
    ASSERT_HRESULT_SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
    const auto values = static_cast<const GroupResult *>(mapped.pData);
    double sum = 0, sum_pq = 0, minimum = 10000, maximum = 0;
    uint32_t count = 0;
    for (UINT i = 0; i < groups; ++i) {
      if (values[i].count == 0) continue;
      sum += values[i].sum;
      sum_pq += values[i].sum_pq;
      count += values[i].count;
      minimum = std::min(minimum, static_cast<double>(values[i].minimum));
      maximum = std::max(maximum, static_cast<double>(values[i].maximum));
    }
    context->Unmap(readback.Get(), 0);
    EXPECT_EQ(count, patches.size());
    EXPECT_NEAR(minimum, expected_min, 0.02);
    EXPECT_NEAR(maximum, expected_max, 0.1);
    EXPECT_NEAR(sum, expected_sum, 0.2);
    EXPECT_NEAR(sum_pq, expected_pq_sum, 0.001);
    ASSERT_HRESULT_SUCCEEDED(context->Map(histogram_readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
    const auto bins = static_cast<const uint32_t *>(mapped.pData);
    EXPECT_EQ(bins[0], 1u);  // Only the black patch belongs in the first bin.
    uint32_t histogram_count = 0;
    for (UINT i = 0; i < 256; ++i) histogram_count += bins[i];
    context->Unmap(histogram_readback.Get(), 0);
    EXPECT_EQ(histogram_count, patches.size());
  }

  TEST(HdrEncoding, VpePqAnalysisUsesCroppedScaledOutputForBothRanges) {
    for (const bool full : { false, true }) check_vpe_p010_analysis(false, full, 10000, 1);
  }

  TEST(HdrEncoding, VpeHlgAnalysisHonorsDisplayPeakForBothRanges) {
    for (const bool full : { false, true }) {
      check_vpe_p010_analysis(true, full, 400, 1.032865f);
      check_vpe_p010_analysis(true, full, 1000, 1.2f);
      check_vpe_p010_analysis(true, full, 4000, 1.48119f);
    }
  }

  TEST(HdrEncoding, FusedPqSnapshotAndHistogramMatchAcrossVariants) {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ASSERT_HRESULT_SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
      nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));

    // Include partial thread groups on both axes.
    constexpr UINT width = 34, height = 18, cells_x = width / 2, cells_y = height / 2;
    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> input;
    ComPtr<ID3D11ShaderResourceView> input_srv;
    ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &input));
    ASSERT_HRESULT_SUCCEEDED(device->CreateShaderResourceView(input.Get(), nullptr, &input_srv));
    context->CSSetShaderResources(0, 1, input_srv.GetAddressOf());

    D3D11_SAMPLER_DESC sampler_desc {};
    sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    ComPtr<ID3D11SamplerState> sampler;
    ASSERT_HRESULT_SUCCEEDED(device->CreateSamplerState(&sampler_desc, &sampler));
    context->CSSetSamplers(0, 1, sampler.GetAddressOf());

    const uint32_t layout[] { 0, 0, width, height, width, height, 0, 0 };
    const struct {
      uint32_t grid_w, grid_h, source_w, source_h, mode;
      float max_nits;
      uint32_t padding[2];
    } analysis { cells_x, cells_y, width, height, 1, 10000.0f, {} };
    D3D11_BUFFER_DESC buffer {};
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer.ByteWidth = sizeof(layout);
    D3D11_SUBRESOURCE_DATA initial { layout, 0, 0 };
    ComPtr<ID3D11Buffer> layout_cb, analysis_cb;
    ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&buffer, &initial, &layout_cb));
    buffer.ByteWidth = sizeof(analysis);
    initial.pSysMem = &analysis;
    ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&buffer, &initial, &analysis_cb));
    ID3D11Buffer *params[] { layout_cb.Get(), analysis_cb.Get() };
    context->CSSetConstantBuffers(1, 2, params);

    const auto cell_nits = [](UINT x, UINT y) -> std::array<float, 2> {
      // Give one neighbor and the bottom-right partial-group cell distinct statistics.
      if (x == 1 && y == 0) return { 80.f, 400.f };
      if (x == cells_x - 1 && y == cells_y - 1) return { 200.f, 1600.f };
      return { 0.f, 800.f };
    };
    std::array<uint32_t, 256> expected_bins {};
    std::array<std::array<double, 4>, cells_x * cells_y> expected_cells {};
    for (UINT y = 0; y < cells_y; ++y) {
      for (UINT x = 0; x < cells_x; ++x) {
        const auto [dark, bright] = cell_nits(x, y);
        const double dark_pq = encode_nits(dark, false, 10000, 1);
        const double bright_pq = encode_nits(bright, false, 10000, 1);
        expected_bins[static_cast<size_t>(dark_pq * 256)] += 2;
        expected_bins[static_cast<size_t>(bright_pq * 256)] += 2;
        expected_cells[y * cells_x + x] = { dark, bright, (dark + bright) / 2.0, (dark_pq + bright_pq) / 2.0 };
      }
    }
    buffer.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    buffer.ByteWidth = sizeof(expected_bins);
    ComPtr<ID3D11Buffer> histogram, readback;
    ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&buffer, nullptr, &histogram));
    D3D11_UNORDERED_ACCESS_VIEW_DESC view {};
    view.Format = DXGI_FORMAT_R32_UINT;
    view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    view.Buffer.NumElements = 256;
    ComPtr<ID3D11UnorderedAccessView> hist_uav;
    ASSERT_HRESULT_SUCCEEDED(device->CreateUnorderedAccessView(histogram.Get(), &view, &hist_uav));
    buffer.Usage = D3D11_USAGE_STAGING;
    buffer.BindFlags = 0;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&buffer, nullptr, &readback));

    desc.Width = cells_x;
    desc.Height = cells_y;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11Texture2D> snapshot, snapshot_readback;
    ComPtr<ID3D11UnorderedAccessView> snapshot_uav;
    ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &snapshot));
    ASSERT_HRESULT_SUCCEEDED(device->CreateUnorderedAccessView(snapshot.Get(), nullptr, &snapshot_uav));
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &snapshot_readback));
    std::array<std::array<uint16_t, 4>, cells_x * cells_y> native_cells {};

    constexpr struct {
      const char *name;
      bool scaled;
      bool cells_2x2;
    } variants[] {
      { "native", false, false },
      { "native 2x2", false, true },
      { "scaled", true, false },
    };
    for (const auto &variant : variants) {
      SCOPED_TRACE(variant.name);
      // At 1:1 with point sampling the scaled variant sees the same checkerboard.
      const auto file = variant.scaled ? "convert_yuv420_p010_cs_perceptual_quantizer_scaled.hlsl" :
                                         "convert_yuv420_p010_cs_perceptual_quantizer.hlsl";
      const auto path = std::filesystem::path(SUNSHINE_SHADERS_DIR) / file;
      const D3D_SHADER_MACRO defines[] {
        { "HDR_ANALYSIS_SNAPSHOT", "1" },
        variant.cells_2x2 ? D3D_SHADER_MACRO { "HDR_ANALYSIS_2X2", "1" } : D3D_SHADER_MACRO {},
        {},
      };
      ComPtr<ID3DBlob> code, errors;
      ASSERT_HRESULT_SUCCEEDED(D3DCompileFromFile(path.c_str(), defines, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main_cs", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors))
        << (errors ? static_cast<const char *>(errors->GetBufferPointer()) : "");
      ComPtr<ID3D11ComputeShader> shader;
      ASSERT_HRESULT_SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
      context->CSSetShader(shader.Get(), nullptr, 0);
      for (UINT phase : { 0u, 1u }) {
        SCOPED_TRACE(phase);
        std::array<std::array<float, 4>, width * height> pixels;
        for (UINT i = 0; i < pixels.size(); ++i) {
          const UINT x = i % width;
          const UINT y = i / width;
          pixels[i].fill(cell_nits(x / 2, y / 2)[(x + y + phase) & 1u] / 80.f);
        }
        context->UpdateSubresource(input.Get(), 0, nullptr, pixels.data(), width * sizeof(pixels[0]), 0);
        const UINT zero[4] {};
        const float unwritten[4] { -1.f, -1.f, -1.f, -1.f };
        context->ClearUnorderedAccessViewUint(hist_uav.Get(), zero);
        context->ClearUnorderedAccessViewFloat(snapshot_uav.Get(), unwritten);
        ID3D11UnorderedAccessView *outputs[] { snapshot_uav.Get(), hist_uav.Get() };
        context->CSSetUnorderedAccessViews(2, 2, outputs, nullptr);
        const UINT dispatch_width = variant.scaled ? cells_x : width;
        const UINT dispatch_height = variant.scaled ? cells_y : height;
        context->Dispatch((dispatch_width + 15) / 16, (dispatch_height + 15) / 16, 1);
        ID3D11UnorderedAccessView *unbound[2] {};
        context->CSSetUnorderedAccessViews(2, 2, unbound, nullptr);
        context->CopyResource(readback.Get(), histogram.Get());
        D3D11_MAPPED_SUBRESOURCE mapped {};
        ASSERT_HRESULT_SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        const auto bins = static_cast<const uint32_t *>(mapped.pData);
        for (size_t bin = 0; bin < expected_bins.size(); ++bin) {
          EXPECT_EQ(bins[bin], expected_bins[bin]) << "PQ bin " << bin;
        }
        context->Unmap(readback.Get(), 0);

        context->CopyResource(snapshot_readback.Get(), snapshot.Get());
        ASSERT_HRESULT_SUCCEEDED(context->Map(snapshot_readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        for (UINT y = 0; y < cells_y; ++y) {
          const auto row = reinterpret_cast<const uint16_t *>(static_cast<const char *>(mapped.pData) + y * mapped.RowPitch);
          for (UINT x = 0; x < cells_x; ++x) {
            SCOPED_TRACE(testing::Message() << "snapshot cell (" << x << ", " << y << ")");
            const auto cell = y * cells_x + x;
            for (UINT channel = 0; channel < 4; ++channel) {
              SCOPED_TRACE(channel);
              const uint16_t bits = row[x * 4 + channel];
              const int exponent = (bits >> 10) & 31;
              EXPECT_EQ(bits & 0x8000, 0) << "negative value or unwritten channel";
              EXPECT_LT(exponent, 31) << "nonfinite value";
              const unsigned mantissa = bits & 1023;
              const double value = std::ldexp(exponent ? 1024 + mantissa : mantissa, std::max(exponent, 1) - 25);
              const double expected = expected_cells[cell][channel];
              // Allow one FP16 step for storage quantization plus a small
              // margin for shader arithmetic in the analytic comparison.
              EXPECT_NEAR(value, expected, std::ldexp(1.0, std::max(exponent, 1) - 25) + 1e-5);
              if (!variant.scaled && !variant.cells_2x2 && phase == 0) {
                native_cells[cell][channel] = bits;
              } else {
                EXPECT_EQ(bits, native_cells[cell][channel]);
              }
            }
          }
        }
        context->Unmap(snapshot_readback.Get(), 0);
      }
    }
  }

  TEST(HdrEncoding, ShaderFallbackStillAnalyzesLinearScRgb) {
    check_vpe_p010_analysis(false, false, 10000, 1, true);
  }
}  // namespace

#endif
