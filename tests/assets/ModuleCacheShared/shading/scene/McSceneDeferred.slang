module McSceneDeferred;
import ocean.McAtmosphere;

RWStructuredBuffer<float> Output;

[shader("compute")]
[numthreads(64, 1, 1)]
void SceneCS(uint3 id : SV_DispatchThreadID)
{
    Output[id.x] = Scatter(float(id.x));
}
