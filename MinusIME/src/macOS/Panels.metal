#include <metal_stdlib>
using namespace metal;

// All coordinates are top-left pixel coordinates, including source rectangles.
struct Quad
{
    float4 rect;
    float4 source;
    float4 tint;
    float4 options; // tile repeats, corner radius, border width
};

struct Vertex
{
    float4 position [[position]];
    float2 local;
    uint index [[flat]];
};

vertex Vertex panelVertex(uint vertexID [[vertex_id]], uint instance [[instance_id]],
                          const device Quad* quads [[buffer(0)]], constant float2& viewport [[buffer(1)]])
{
    float2 corner = float2(vertexID & 1, vertexID >> 1);
    float4 rect = quads[instance].rect;
    float2 local = corner * rect.zw;
    float2 ndc = (rect.xy + local) / viewport * float2(2, -2) + float2(-1, 1);
    return {float4(ndc, 0, 1), local, instance};
}

fragment float4 panelFragment(Vertex in [[stage_in]], const device Quad* quads [[buffer(0)]],
                              texture2d<float> image [[texture(0)]])
{
    Quad q = quads[in.index];
    if (q.source.z == 0)
    {
        if (q.options.z == 0)
        {
            return q.tint;
        }
        float2 halfSize = q.rect.zw * 0.5;
        float radius = min(q.options.z, min(halfSize.x, halfSize.y));
        float2 d = abs(in.local - halfSize) - halfSize + radius;
        float distance = length(max(d, 0.0)) + min(max(d.x, d.y), 0.0) - radius;
        float coverage = saturate(0.5 - distance);
        if (q.options.w > 0)
        {
            coverage -= saturate(0.5 - distance - q.options.w);
        }
        return q.tint * coverage;
    }
    constexpr sampler linearSampler(coord::pixel, filter::linear, address::clamp_to_edge);
    constexpr sampler pointSampler(coord::pixel, filter::nearest, address::clamp_to_edge);
    float2 uv = fract(in.local / q.rect.zw * q.options.xy) * q.source.zw;
    // Keep linear sampling inside each slice, even for a one-pixel divider.
    uv = q.source.xy + clamp(uv, float2(0.5), max(q.source.zw - 0.5, 0.5));
    float4 texel = q.options.z < 0 ? image.sample(pointSampler, uv) : image.sample(linearSampler, uv);
    return texel * q.tint;
}
