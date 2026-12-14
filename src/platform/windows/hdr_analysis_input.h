/**
 * @file src/platform/windows/hdr_analysis_input.h
 * @brief Select a full-frame scRGB input for D3D11 HDR analysis.
 */
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

namespace platf::dxgi {
  enum class hdr_analysis_input_e { skip, copy, direct };

  // Pass a view only when analysis will finish reading it before the PS draw.
  inline hdr_analysis_input_e
  select_hdr_analysis_input(const D3D11_TEXTURE2D_DESC &expected,
                            ID3D11Texture2D *texture,
                            ID3D11ShaderResourceView *draw_srv) {
    if (!texture) return hdr_analysis_input_e::skip;

    D3D11_TEXTURE2D_DESC desc {};
    texture->GetDesc(&desc);
    // A resized WGC window can differ from the display-sized analysis constants.
    if (expected.Width != desc.Width || expected.Height != desc.Height ||
        expected.MipLevels != desc.MipLevels || expected.ArraySize != desc.ArraySize ||
        expected.Format != desc.Format || expected.SampleDesc.Count != desc.SampleDesc.Count ||
        expected.SampleDesc.Quality != desc.SampleDesc.Quality) {
      return hdr_analysis_input_e::skip;
    }
    if (!draw_srv) return hdr_analysis_input_e::copy;

    D3D11_SHADER_RESOURCE_VIEW_DESC view {};
    draw_srv->GetDesc(&view);
    if (view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || view.Format != desc.Format ||
        view.Texture2D.MostDetailedMip != 0 || view.Texture2D.MipLevels != 1) {
      return hdr_analysis_input_e::copy;
    }

    // A pre-encode filter can replace both the texture and its view.
    Microsoft::WRL::ComPtr<ID3D11Resource> resource;
    draw_srv->GetResource(resource.GetAddressOf());
    return resource.Get() == texture ? hdr_analysis_input_e::direct : hdr_analysis_input_e::copy;
  }
}  // namespace platf::dxgi
