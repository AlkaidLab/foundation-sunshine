// One lane per bin in a 16x16 group. Callers synchronize after clearing and
// again after all votes, including lanes outside the active image.
groupshared uint hdr_histogram_bins[256];

void AddHdrHistogramSample(float pq)
{
    uint bin = min((uint)(pq * 256.0), 255u);
    InterlockedAdd(hdr_histogram_bins[bin], 1u);
}

void MergeHdrHistogramBin(uint lane)
{
    uint count = hdr_histogram_bins[lane];
    if (count != 0) InterlockedAdd(globalHistogram[lane], count);
}
