module StorageNoFormat;

// A storage texture with no [format]. WGSL states r32float in the code. SPIR-V states Unknown, so the code
// needs the without-format capabilities.

RWTexture3D<float> Volume;

[shader("compute")]
[numthreads(4, 4, 4)]
void MainCS(uint3 id : SV_DispatchThreadID)
{
    Volume[id] = Volume[id] + 1.0f;
}
