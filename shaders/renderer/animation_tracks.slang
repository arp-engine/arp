// Shared original-key sampling semantics for both GPU animation paths.
struct AnimationTrack {
    uint firstKey;
    uint keyCount;
    uint interpolation;
    uint sorted;
};
struct AnimationTracks {
    AnimationTrack translation;
    AnimationTrack rotation;
    AnimationTrack scale;
};
struct AnimationKey {
    float4 value;
    float time;
    uint reserved0;
    uint reserved1;
    uint reserved2;
};
float4 sampleTrack(StructuredBuffer<AnimationKey> keys, AnimationTrack track, uint path, float time, float4 bind)
{
    if (track.firstKey == 0xffffffffu)
        return bind;
    if (track.keyCount == 0u)
        return path == 1u ? float4(0, 0, 0, 1)
            : path == 2u ? float4(1, 1, 1, 0) : float4(0, 0, 0, 0);
    AnimationKey first = keys[track.firstKey];
    AnimationKey last = keys[track.firstKey + track.keyCount - 1u];
    if (time <= first.time)
        return first.value;
    if (time >= last.time)
        return last.value;
    uint right = 1u;
    if (track.sorted != 0u) {
        uint end = track.keyCount;
        while (right < end) {
            uint middle = right + (end - right) / 2u;
            if (keys[track.firstKey + middle].time < time)
                right = middle + 1u;
            else
                end = middle;
        }
    } else {
        while (right < track.keyCount && time > keys[track.firstKey + right].time)
            ++right;
    }
    if (right == track.keyCount)
        return last.value;
    AnimationKey a = keys[track.firstKey + right - 1u];
    AnimationKey b = keys[track.firstKey + right];
    float width = b.time - a.time;
    float amount = width <= 0.f ? 0.f : clamp((time - a.time) / width, 0.f, 1.f);
    if (path == 1u && dot(a.value, b.value) < 0.f)
        a.value = -a.value;
    float4 result = a.value + (b.value - a.value) * amount;
    return path == 1u ? normalizeAnimationQuaternion(result) : result;
}

