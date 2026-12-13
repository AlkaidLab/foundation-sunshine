// Compute-shader RGB -> NV12/P010 converter (Phase 1: type0, no rotation/scaling).
//
// Each threadgroup writes a 16x16 block of Y plane + 8x8 block of UV plane.
// One source RGB sample per thread is cached in groupshared memory, then reused
// for both Y (per pixel) and UV (type-0 sited chroma tent, matching the
// LEFT_SUBSAMPLING PS).
//
// Includer must `#define CONVERT_FUNCTION fn` before including this file.
//
// Bindings:
//   t0 : Texture2D<float4>      source RGB (sRGB BGRA8 or scRGB FP16)
//   s0 : SamplerState           (unused on this fast path; we do integer Load)
//   u0 : RWTexture2D<float>     Y plane view  (R8_UNORM for NV12, R16_UNORM for P010)
//   u1 : RWTexture2D<float2>    UV plane view (R8G8_UNORM / R16G16_UNORM)
//   b0 : color_matrix_cbuffer   (same layout as PS path)
//   b1 : layout_cbuffer         (output rect, source size)

Texture2D<float4> source_image : register(t0);

RWTexture2D<float>  y_plane_uav  : register(u0);
RWTexture2D<float2> uv_plane_uav : register(u1);

cbuffer color_matrix_cbuffer : register(b0) {
    float4 color_vec_y;
    float4 color_vec_u;
    float4 color_vec_v;
    float2 range_y;
    float2 range_uv;
};

// Output rect: where we write inside the destination texture (aspect-ratio padded).
// Source size: source texture dimensions. For type0 these are equal to rect size.
cbuffer cs_layout_cbuffer : register(b1) {
    int2  out_rect_offset;   // top-left of active rect in dest (Y plane coords)
    int2  out_rect_size;     // active rect width/height (== source size for type0)
    int2  src_size;          // source texture size (Load needs integer coords)
    int2  cs_layout_pad;
};

#ifdef HDR_ANALYSIS_DIRECT_REDUCE
struct GroupResult {
    float minMaxRGB;
    float maxMaxRGB;
    float sumMaxRGB;
    float sumMaxRGB_PQ;
    uint  pixelCount;
};

RWStructuredBuffer<GroupResult> hdr_group_results_uav : register(u2);
RWBuffer<uint> globalHistogram : register(u3);
#include "include/hdr_analysis_histogram.hlsl"

cbuffer hdr_analysis_direct_cbuffer : register(b2) {
    uint  hdr_analysis_groups_x;
    float hdr_analysis_max_nits;
    float hdr_analysis_max_pq;
    uint  hdr_analysis_pad;
};
#endif

#define CS_TILE 16

// Column 0 is a left halo: s_rgb[y][k] holds the pixel at tile column (k - 1).
// The type-0 chroma tent reaches one pixel to the left of each 2x2 block, which
// for GTid.x == 0 lives in the previous threadgroup.
groupshared float3 s_rgb[CS_TILE][CS_TILE + 1];
#ifdef HDR_ANALYSIS_DIRECT_REDUCE
groupshared float gs_min[256];
groupshared float gs_max[256];
groupshared float gs_sum[256];
groupshared float gs_sum_pq[256];
groupshared uint  gs_count[256];
#endif

[numthreads(CS_TILE, CS_TILE, 1)]
void main_cs(uint3 DTid : SV_DispatchThreadID,
             uint3 GTid : SV_GroupThreadID,
             uint3 GId  : SV_GroupID,
             uint  lane : SV_GroupIndex)
{
    // Position inside the output rect (one pixel per thread, Y-plane resolution).
    int2 rect_pos = int2(DTid.xy);

    // Source position == rect position for type0 (no scale, no rotation).
    int2 src_pos = rect_pos;

    // Out-of-rect / out-of-source pixels load black (still need LDS write so neighbors are valid).
    float3 src_rgb = float3(0.0, 0.0, 0.0);
    bool inside_rect = (rect_pos.x < out_rect_size.x && rect_pos.y < out_rect_size.y);
    if (inside_rect && src_pos.x < src_size.x && src_pos.y < src_size.y) {
        src_rgb = source_image.Load(int3(src_pos, 0)).rgb;
    }
    s_rgb[GTid.y][GTid.x + 1] = src_rgb;

    // Left halo column, needed by the chroma tent of the leftmost 2x2 block.
    // At the rect's left edge we replicate the first column, which is exactly what
    // the pixel shader's CLAMP sampler does.
    if (GTid.x == 0u) {
        float3 halo_rgb = src_rgb;
        int halo_x = rect_pos.x - 1;
        if (halo_x >= 0 && halo_x < src_size.x && inside_rect && src_pos.y < src_size.y) {
            halo_rgb = source_image.Load(int3(halo_x, src_pos.y, 0)).rgb;
        }
        s_rgb[GTid.y][0] = halo_rgb;
    }

#ifdef HDR_ANALYSIS_DIRECT_REDUCE
    hdr_histogram_bins[lane] = 0;
#endif
    GroupMemoryBarrierWithGroupSync();

    // ---- Y plane (per pixel) ----
#ifdef HDR_ANALYSIS_DIRECT_REDUCE
    float nits = 0.0;
    float pq = 0.0;
#endif
    if (inside_rect) {
#if defined(HDR_ANALYSIS_DIRECT_REDUCE) && defined(HDR_ANALYSIS_PQ_REUSE)
        float3 rec2020_nits = Rec709toRec2020(src_rgb) * 80.0;
        float3 rgb_y = NitsToPQ(rec2020_nits);
        float3 clamped_nits = max(rec2020_nits, 0.0);
        nits = min(max(max(clamped_nits.r, clamped_nits.g), clamped_nits.b), hdr_analysis_max_nits);
        pq = min(max(max(rgb_y.r, rgb_y.g), rgb_y.b), hdr_analysis_max_pq);
#else
        float3 rgb_y = CONVERT_FUNCTION(src_rgb);
#ifdef HDR_ANALYSIS_DIRECT_REDUCE
        float3 rec2020_nits = max(Rec709toRec2020(src_rgb) * 80.0, 0.0);
        nits = min(max(max(rec2020_nits.r, rec2020_nits.g), rec2020_nits.b), hdr_analysis_max_nits);
        pq = NitsToPQ(nits.xxx).x;
#endif
#endif
        float y = dot(color_vec_y.xyz, rgb_y) + color_vec_y.w;
        y = y * range_y.x + range_y.y;

        int2 y_dst = rect_pos + out_rect_offset;
        y_plane_uav[uint2(y_dst)] = y;
    }

#ifdef HDR_ANALYSIS_DIRECT_REDUCE
    if (inside_rect) {
        AddHdrHistogramSample(pq);
        gs_min[lane] = nits;
        gs_max[lane] = nits;
        gs_sum[lane] = nits;
        gs_sum_pq[lane] = pq;
        gs_count[lane] = 1u;
    } else {
        gs_min[lane] = 100000.0;
        gs_max[lane] = 0.0;
        gs_sum[lane] = 0.0;
        gs_sum_pq[lane] = 0.0;
        gs_count[lane] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    MergeHdrHistogramBin(lane);

    [unroll]
    for (uint stride = 128; stride > 0; stride >>= 1) {
        if (lane < stride) {
            gs_min[lane] = min(gs_min[lane], gs_min[lane + stride]);
            gs_max[lane] = max(gs_max[lane], gs_max[lane + stride]);
            gs_sum[lane] += gs_sum[lane + stride];
            gs_sum_pq[lane] += gs_sum_pq[lane + stride];
            gs_count[lane] += gs_count[lane + stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (lane == 0u) {
        GroupResult gr;
        gr.minMaxRGB = gs_min[0];
        gr.maxMaxRGB = gs_max[0];
        gr.sumMaxRGB = gs_sum[0];
        gr.sumMaxRGB_PQ = gs_sum_pq[0];
        gr.pixelCount = gs_count[0];
        hdr_group_results_uav[GId.y * hdr_analysis_groups_x + GId.x] = gr;
    }
#endif

    // ---- UV plane (one thread per 2x2 block) ----
    // Only threads at even (gx, gy) within the tile emit a UV pixel.
    if ((GTid.x & 1u) == 0u && (GTid.y & 1u) == 0u) {
        if (rect_pos.x >= out_rect_size.x || rect_pos.y >= out_rect_size.y) {
            return;
        }

        // Type-0 chroma siting (the H.264/HEVC default when chroma_sample_loc is
        // unspecified): horizontally co-sited with the left luma column, vertically
        // centred between the two luma rows. That is a [1/4, 1/2, 1/4] horizontal
        // tent times a [1/2, 1/2] vertical average -- the same effective filter the
        // LEFT_SUBSAMPLING pixel shader gets from its two bilinear taps. A plain 2x2
        // box would instead sit half a luma pixel to the right.
        uint lx = GTid.x;       // pixel at rect_pos.x - 1 (halo column when GTid.x == 0)
        uint cx = GTid.x + 1u;  // pixel at rect_pos.x
        // Replicate at the right/bottom edges, matching the clamped sampler.
        uint rx = (rect_pos.x + 1 < out_rect_size.x) ? (GTid.x + 2u) : cx;
        uint ty = GTid.y;
        uint by = (rect_pos.y + 1 < out_rect_size.y) ? (GTid.y + 1u) : ty;

        float3 rgb_avg = (s_rgb[ty][lx] + s_rgb[by][lx]) * 0.125 +
                         (s_rgb[ty][cx] + s_rgb[by][cx]) * 0.25 +
                         (s_rgb[ty][rx] + s_rgb[by][rx]) * 0.125;

        float3 rgb_uv = CONVERT_FUNCTION(rgb_avg);
        float u = dot(color_vec_u.xyz, rgb_uv) + color_vec_u.w;
        float v = dot(color_vec_v.xyz, rgb_uv) + color_vec_v.w;
        u = u * range_uv.x + range_uv.y;
        v = v * range_uv.x + range_uv.y;

        int2 uv_dst = (rect_pos + out_rect_offset) >> 1;
        uv_plane_uav[uint2(uv_dst)] = float2(u, v);
    }
}
