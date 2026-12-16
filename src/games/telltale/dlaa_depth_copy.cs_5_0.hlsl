// Converts the scene depth copy (any single channel depth view format) to the R32_FLOAT texture DLSS reads.
Texture2D<float> source_depth : register(t0);
RWTexture2D<float> device_depth : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 thread_id : SV_DispatchThreadID) {
  uint width, height;
  device_depth.GetDimensions(width, height);
  if (thread_id.x >= width || thread_id.y >= height) return;
  device_depth[thread_id.xy] = source_depth[thread_id.xy];
}
