module StorageFormatProbe;

// One write-only storage texture for each accepted format, written with the `[format]` attribute. Each variable
// is named for its case in StorageFormat, and the test reads the format of each binding back from the manifest.

[format("rgba8")] WTexture2D<float4> Rgba8Unorm;
[format("rgba8_snorm")] WTexture2D<float4> Rgba8Snorm;
[format("rgba16f")] WTexture2D<float4> Rgba16Float;
[format("r32f")] WTexture2D<float> R32Float;
[format("rg32f")] WTexture2D<float2> Rg32Float;
[format("rgba32f")] WTexture2D<float4> Rgba32Float;

[shader("compute")]
[numthreads(8, 8, 1)]
void MainCS(uint3 id : SV_DispatchThreadID)
{
    Rgba8Unorm.Store(id.xy, float4(1.0f, 0.0f, 0.0f, 1.0f));
    Rgba8Snorm.Store(id.xy, float4(-1.0f, 0.0f, 0.0f, 1.0f));
    Rgba16Float.Store(id.xy, float4(2.0f));
    R32Float.Store(id.xy, 3.0f);
    Rg32Float.Store(id.xy, float2(4.0f, 5.0f));
    Rgba32Float.Store(id.xy, float4(6.0f));
}
