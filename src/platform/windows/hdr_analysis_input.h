/**
 * @file src/platform/windows/hdr_analysis_input.h
 * @brief Validate the draw view for direct HDR analysis.
 */
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

namespace platf::dxgi {
  // The caller has already checked the texture layout against the analysis grid.
  inline bool
  can_reuse_hdr_analysis_srv(ID3D11Texture2D *input, ID3D11ShaderResourceView *srv) {
    if (!srv) return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC view {};
    srv->GetDesc(&view);
    if (view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || view.Format != DXGI_FORMAT_R16G16B16A16_FLOAT ||
        view.Texture2D.MostDetailedMip != 0 || view.Texture2D.MipLevels != 1) {
      return false;
    }

    // A filter may replace the capture texture with a same-sized private output.
    Microsoft::WRL::ComPtr<ID3D11Resource> resource;
    srv->GetResource(resource.GetAddressOf());
    return resource.Get() == input;
  }
}  // namespace platf::dxgi
