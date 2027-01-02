// The converter stores per-cell extrema and means in the snapshot. It builds
// the PQ histogram while the individual pixels are still available.
#ifdef HDR_ANALYSIS_SNAPSHOT

RWTexture2D<float4> hdr_analysis_snapshot_uav : register(u2);
RWBuffer<uint> globalHistogram : register(u3);
#include "include/hdr_analysis_histogram.hlsl"

// Matches AnalysisParams so one buffer can serve this converter and pass 1.
// source_size and has_cell_statistics are intentionally unused by the converter.
cbuffer hdr_analysis_snapshot_cbuffer : register(b2) {
    uint2 hdr_analysis_snapshot_size;
    uint2 hdr_analysis_snapshot_source_size;
    uint hdr_analysis_snapshot_has_cell_statistics;
    float hdr_analysis_snapshot_max_nits;
    uint2 hdr_analysis_snapshot_pad;
};

float HdrAnalysisMaxRgbNits(float3 sc_rgb)
{
    float3 rec2020_nits = max(Rec709toRec2020(sc_rgb) * 80.0, 0.0);
    return min(
        max(max(rec2020_nits.r, rec2020_nits.g), rec2020_nits.b),
        hdr_analysis_snapshot_max_nits
    );
}

void GetHdrAnalysisCellGeometry(
    uint2 cell,
    uint2 extent,
    out uint2 cell_begin,
    out uint2 cell_end)
{
    cell_begin = (cell * extent) / hdr_analysis_snapshot_size;
    cell_end = ((cell + 1) * extent) / hdr_analysis_snapshot_size;
}

bool GetHdrAnalysisCell(
    int2 output_position,
    int2 output_size,
    out uint2 analysis_position,
    out uint2 cell_begin,
    out uint2 cell_end)
{
    uint2 position = uint2(output_position);
    uint2 extent = uint2(output_size);

    // Invert the floor partition used by GetHdrAnalysisCellGeometry:
    // [floor(i * extent / cells), floor((i + 1) * extent / cells)).
    analysis_position = min(
        (((position + 1) * hdr_analysis_snapshot_size) - 1) / extent,
        hdr_analysis_snapshot_size - 1
    );
    GetHdrAnalysisCellGeometry(analysis_position, extent, cell_begin, cell_end);
    return all(position == cell_begin);
}

void StoreHdrAnalysisCellStats(
    uint2 analysis_position,
    float min_maxrgb_nits,
    float max_maxrgb_nits,
    float sum_maxrgb_nits,
    float sum_maxrgb_pq,
    uint pixel_count)
{
    // Store the average rather than the sum because a cell sum can overflow FP16.
    // The compact snapshot intentionally accepts FP16 quantization (up to about
    // 8 nits ULP near 10,000 nits) instead of copying a full-resolution texture.
    hdr_analysis_snapshot_uav[analysis_position] = float4(
        min_maxrgb_nits,
        max_maxrgb_nits,
        sum_maxrgb_nits / max(pixel_count, 1u),
        sum_maxrgb_pq / max(pixel_count, 1u)
    );
}

#endif
