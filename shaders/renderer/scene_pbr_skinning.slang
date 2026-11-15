struct ScenePbrInfluences
{
    uint4 joints;
    float4 weights;
};
struct ScenePbrSkinRows
{
    float4 row0;
    float4 row1;
    float4 row2;
    float4 row3;
};
// Every lane, resource range and finite nonsingular blended affine transform
// is admitted by ScenePbrGeometry before this immutable frame is submitted.
ScenePbrVertex arpScenePbrSkin(ScenePbrVertex vertex, uint id)
{
    ScenePbrInfluences influence = SceneInfluences[id];
    precise float4 r0 = float4(0);
    precise float4 r1 = float4(0);
    precise float4 r2 = float4(0);
    [unroll]
    for (uint lane = 0; lane < 4; ++lane)
    {
        ScenePbrSkinRows skin = SceneSkinMatrices[influence.joints[lane]];
        r0 += skin.row0 * influence.weights[lane];
        r1 += skin.row1 * influence.weights[lane];
        r2 += skin.row2 * influence.weights[lane];
    }
    float3 c0 = cross(r1.xyz, r2.xyz);
    float3 c1 = cross(r2.xyz, r0.xyz);
    float3 c2 = cross(r0.xyz, r1.xyz);
    float determinant = dot(r0.xyz, c0);
    float3 normal = normalize(float3(dot(c0, vertex.normal.xyz),
        dot(c1, vertex.normal.xyz), dot(c2, vertex.normal.xyz)) / determinant);
    float3 tangent = float3(dot(r0.xyz, vertex.tangent.xyz),
        dot(r1.xyz, vertex.tangent.xyz), dot(r2.xyz, vertex.tangent.xyz));
    tangent = normalize(tangent - normal * dot(tangent, normal));
    vertex.position = float4(dot(r0, vertex.position), dot(r1, vertex.position),
        dot(r2, vertex.position), 1.0);
    vertex.normal = float4(normal, 0.0);
    vertex.tangent = float4(tangent, vertex.tangent.w * (determinant < 0.0 ? -1.0 : 1.0));
    return vertex;
}
