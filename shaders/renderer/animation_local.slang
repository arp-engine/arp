struct AnimationLocal {
    float4 translation;
    float4 rotation;
    float4 scale;
};

float4 normalizeAnimationQuaternion(float4 q)
{
    float magnitude = sqrt(dot(q, q));
    return magnitude <= 0.000001f ? float4(0, 0, 0, 1) : q / magnitude;
}

AnimationLocal blendLocal(AnimationLocal a, AnimationLocal b, float amount)
{
    // animation::lerp uses normalized component interpolation (no sign flip),
    // distinct from the shortest-arc interpolation inside a legacy track.
    AnimationLocal result;
    result.translation = a.translation + (b.translation - a.translation) * amount;
    result.rotation = normalizeAnimationQuaternion(a.rotation + (b.rotation - a.rotation) * amount);
    result.scale = a.scale + (b.scale - a.scale) * amount;
    return result;
}

float4x4 localMatrix(AnimationLocal local)
{
    float4 q = normalizeAnimationQuaternion(local.rotation);
    float x = q.x, y = q.y, z = q.z, w = q.w;
    float3 s = local.scale.xyz;
    return float4x4(
        (1.f - 2.f * (y*y + z*z))*s.x, 2.f*(x*y - w*z)*s.y, 2.f*(x*z + w*y)*s.z, local.translation.x,
        2.f*(x*y + w*z)*s.x, (1.f - 2.f*(x*x + z*z))*s.y, 2.f*(y*z - w*x)*s.z, local.translation.y,
        2.f*(x*z - w*y)*s.x, 2.f*(y*z + w*x)*s.y, (1.f - 2.f*(x*x + y*y))*s.z, local.translation.z,
        0.f, 0.f, 0.f, 1.f);
}

