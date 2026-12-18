#type vertex
#version 450 core

#ifdef OLO_VULKAN
layout(std430, binding = 57) readonly buffer OloVertexPull
{
    uint v[];
} b_Vertices;

vec4 readFour(int offset)
{
    return uintBitsToFloat(uvec4(b_Vertices.v[offset], b_Vertices.v[offset + 1],
                                 b_Vertices.v[offset + 2], b_Vertices.v[offset + 3]));
}
#else
layout(location = 0) in vec4 a_PositionLocal;
layout(location = 1) in vec4 a_SizeWidthDash;
layout(location = 2) in vec4 a_Radii;
layout(location = 3) in vec4 a_Fill;
layout(location = 4) in vec4 a_End;
layout(location = 5) in vec4 a_Border;
layout(location = 6) in vec4 a_Shadow;
layout(location = 7) in vec4 a_OffsetBlurIcon;
layout(location = 8) in int a_EntityID;
#endif

layout(std140, binding = 0) uniform Camera
{
    mat4 u_ViewProjection;
};

layout(location = 0) out vec2 v_Local;
layout(location = 1) flat out vec4 v_SizeWidthDash;
layout(location = 2) flat out vec4 v_Radii;
layout(location = 3) flat out vec4 v_Fill;
layout(location = 4) flat out vec4 v_End;
layout(location = 5) flat out vec4 v_Border;
layout(location = 6) flat out vec4 v_Shadow;
layout(location = 7) flat out vec4 v_OffsetBlurIcon;
layout(location = 8) flat out int v_EntityID;

void main()
{
#ifdef OLO_VULKAN
    int base = gl_VertexIndex * 33;
    vec4 a_PositionLocal = readFour(base + 0);
    vec4 a_SizeWidthDash = readFour(base + 4);
    vec4 a_Radii = readFour(base + 8);
    vec4 a_Fill = readFour(base + 12);
    vec4 a_End = readFour(base + 16);
    vec4 a_Border = readFour(base + 20);
    vec4 a_Shadow = readFour(base + 24);
    vec4 a_OffsetBlurIcon = readFour(base + 28);
    int a_EntityID = int(b_Vertices.v[base + 32]);
#endif
    gl_Position = u_ViewProjection * vec4(a_PositionLocal.xy, 0.0, 1.0);
    v_Local = a_PositionLocal.zw;
    v_SizeWidthDash = a_SizeWidthDash;
    v_Radii = a_Radii;
    v_Fill = a_Fill;
    v_End = a_End;
    v_Border = a_Border;
    v_Shadow = a_Shadow;
    v_OffsetBlurIcon = a_OffsetBlurIcon;
    v_EntityID = a_EntityID;
}

#type fragment
#version 450 core

#include "include/BindlessHeap.glsl"
#ifdef OLO_BINDLESS
#define u_Texture OLO_HEAP_TEX_2D(0)
#else
layout(binding = 0) uniform sampler2D u_Texture;
#endif

layout(location = 0) in vec2 v_Local;
layout(location = 1) flat in vec4 v_SizeWidthDash;
layout(location = 2) flat in vec4 v_Radii;
layout(location = 3) flat in vec4 v_Fill;
layout(location = 4) flat in vec4 v_End;
layout(location = 5) flat in vec4 v_Border;
layout(location = 6) flat in vec4 v_Shadow;
layout(location = 7) flat in vec4 v_OffsetBlurIcon;
layout(location = 8) flat in int v_EntityID;

layout(location = 0) out vec4 o_Color;
layout(location = 1) out int o_EntityID;
layout(location = 2) out vec2 o_ViewNormal;

float roundedBox(vec2 p)
{
    vec2 side = p.y < 0.0 ? v_Radii.xy : v_Radii.wz;
    float r = p.x < 0.0 ? side.x : side.y;
    vec2 q = abs(p) - v_SizeWidthDash.xy + r;
    return min(max(q.x, q.y), 0.0) + length(max(q, vec2(0.0))) - r;
}

void main()
{
    o_ViewNormal = vec2(-2.0);
    vec2 extent = v_SizeWidthDash.xy;
    vec2 uv = 0.5 + 0.5 * v_Local / extent;
    float icon = v_OffsetBlurIcon.w;
    if (icon >= 0.0)
    {
        vec2 tile = vec2(mod(icon, 4.0), floor(icon / 4.0));
        vec2 sampleUV = (tile + clamp(uv, 0.5 / 64.0, 63.5 / 64.0)) * 0.25;
        float distanceToStroke = (texture(u_Texture, sampleUV).r - 0.5) * 6.0;
        float aa = max(fwidth(uv.x), fwidth(uv.y)) * 24.0;
        float alpha = v_Fill.a * clamp(0.5 + distanceToStroke / aa, 0.0, 1.0);
        if (alpha <= 0.0 || any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
            discard;
        o_Color = vec4(v_Fill.rgb, alpha);
        o_EntityID = v_EntityID;
        return;
    }

    float d = roundedBox(v_Local);
    float aa = max(fwidth(d), 0.001);
    float edge = clamp(0.5 - d / aa, 0.0, 1.0);
    float interior = clamp(0.5 - (d + v_SizeWidthDash.z) / aa, 0.0, 1.0);
    float border = edge - interior;
    float dash = v_SizeWidthDash.w;
    if (dash > 0.0)
    {
        vec2 q = abs(v_Local) - extent;
        float along = q.x > q.y ? v_Local.y : v_Local.x;
        float phase = abs(mod(along, 2.0 * dash) - dash);
        border *= smoothstep(0.5 * dash - 0.5 * aa, 0.5 * dash + 0.5 * aa, phase);
    }

    vec4 fill = mix(v_Fill, v_End, clamp(uv.y, 0.0, 1.0));
    // Composite in premultiplied space, returning straight alpha to Renderer2D.
    float strokeAlpha = border * v_Border.a;
    float fillAlpha = (edge - strokeAlpha) * fill.a;
    float bodyAlpha = strokeAlpha + fillAlpha;
    float blur = max(0.5 * aa, v_OffsetBlurIcon.z);
    float shadow = 1.0 - smoothstep(-blur, blur, roundedBox(v_Local - v_OffsetBlurIcon.xy));
    float shadowAlpha = (1.0 - bodyAlpha) * v_Shadow.a * shadow;
    float alpha = bodyAlpha + shadowAlpha;
    if (alpha <= 0.0)
        discard;
    vec3 rgb = v_Border.rgb * strokeAlpha + fill.rgb * fillAlpha + v_Shadow.rgb * shadowAlpha;
    o_Color = vec4(rgb / alpha, alpha);
    o_EntityID = edge > 0.5 ? v_EntityID : -1;
}
