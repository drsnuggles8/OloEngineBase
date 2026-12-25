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
layout(location = 8) in vec4 a_Outline;
layout(location = 9) in vec4 a_Material;
layout(location = 10) in vec4 a_LineDepth;
layout(location = 11) in vec4 a_Line;
layout(location = 12) in int a_EntityID;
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
layout(location = 8) flat out vec4 v_Outline;
layout(location = 9) flat out vec4 v_Material;
layout(location = 10) flat out vec4 v_LineDepth;
layout(location = 11) flat out vec4 v_Line;
layout(location = 12) flat out int v_EntityID;

void main()
{
#ifdef OLO_VULKAN
    int base = gl_VertexIndex * 49;
    vec4 a_PositionLocal = readFour(base + 0);
    vec4 a_SizeWidthDash = readFour(base + 4);
    vec4 a_Radii = readFour(base + 8);
    vec4 a_Fill = readFour(base + 12);
    vec4 a_End = readFour(base + 16);
    vec4 a_Border = readFour(base + 20);
    vec4 a_Shadow = readFour(base + 24);
    vec4 a_OffsetBlurIcon = readFour(base + 28);
    vec4 a_Outline = readFour(base + 32);
    vec4 a_Material = readFour(base + 36);
    vec4 a_LineDepth = readFour(base + 40);
    vec4 a_Line = readFour(base + 44);
    int a_EntityID = int(b_Vertices.v[base + 48]);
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
    v_Outline = a_Outline;
    v_Material = a_Material;
    v_LineDepth = a_LineDepth;
    v_Line = a_Line;
    v_EntityID = a_EntityID;
}

#type fragment
#version 450 core

#include "include/BindlessHeap.glsl"
#include "include/SrgbEncode.glsl"
#ifdef OLO_BINDLESS
#define u_Texture OLO_HEAP_TEX_2D(0)
#define u_Material OLO_HEAP_TEX_2D(1)
#else
layout(binding = 0) uniform sampler2D u_Texture;
layout(binding = 1) uniform sampler2D u_Material;
#endif

layout(location = 0) in vec2 v_Local;
layout(location = 1) flat in vec4 v_SizeWidthDash;
layout(location = 2) flat in vec4 v_Radii;
layout(location = 3) flat in vec4 v_Fill;
layout(location = 4) flat in vec4 v_End;
layout(location = 5) flat in vec4 v_Border;
layout(location = 6) flat in vec4 v_Shadow;
layout(location = 7) flat in vec4 v_OffsetBlurIcon;
layout(location = 8) flat in vec4 v_Outline;   // kind, size, angle, sweep
layout(location = 9) flat in vec4 v_Material;  // tile, hatch pitch, sheen, radial
layout(location = 10) flat in vec4 v_LineDepth; // line inset, line width, depth, encode material
layout(location = 11) flat in vec4 v_Line;
layout(location = 12) flat in int v_EntityID;

layout(location = 0) out vec4 o_Color;
layout(location = 1) out int o_EntityID;
layout(location = 2) out vec2 o_ViewNormal;

// UIOutline (Scene/Components.h). Local space is y down with its origin in the middle.
const int OUTLINE_ROUNDED = 0;
const int OUTLINE_NOTCHED = 1;
const int OUTLINE_CUT = 2;
const int OUTLINE_ARROW_RIGHT = 3;
const int OUTLINE_ARROW_LEFT = 4;
const int OUTLINE_PENNANT = 5;
const int OUTLINE_TRIANGLE = 6;
const int OUTLINE_DIAMOND = 7;
const int OUTLINE_ELLIPSE = 8;
const int OUTLINE_ARC = 9;
const int OUTLINE_NEEDLE = 10;
const int OUTLINE_LINE = 11;
const int OUTLINE_ARCHED = 12;
const int OUTLINE_GABLED = 13;
const int OUTLINE_SCALLOPED = 14;
const int OUTLINE_PERFORATED = 15;
const int OUTLINE_TORN = 16;
const int OUTLINE_TAG = 17;

const float PI = 3.14159265;
// UIIconAtlas::Columns: the atlas is that many tiles each way.
const float ATLAS_COLUMNS = 8.0;

float box(vec2 p, vec2 b)
{
    vec2 q = abs(p) - b;
    return min(max(q.x, q.y), 0.0) + length(max(q, vec2(0.0)));
}

// The amount for this quadrant's corner, from amounts clockwise from the top left.
float corner(vec2 p)
{
    vec2 side = p.y < 0.0 ? v_Radii.xy : v_Radii.wz;
    return p.x < 0.0 ? side.x : side.y;
}

float roundedBox(vec2 p, vec2 b)
{
    float r = corner(p);
    vec2 q = abs(p) - b + r;
    return min(max(q.x, q.y), 0.0) + length(max(q, vec2(0.0))) - r;
}

float segment(vec2 p, vec2 a, vec2 b)
{
    vec2 pa = p - a;
    vec2 ba = b - a;
    return length(pa - ba * clamp(dot(pa, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0));
}

// A box whose right edge is drawn out to a point (depth > 0) or cut in to one (depth < 0),
// its corners rounded by moving the edges in by r and growing the result by r.
float pointedBox(vec2 p, vec2 b, float depth, float r)
{
    vec2 q = vec2(p.x, abs(p.y));
    vec2 n = normalize(vec2(b.y, depth));
    float tip = b.x + min(depth, 0.0) - r / n.x;
    float top = b.y - r;
    float left = r - b.x;
    vec2 shoulder = vec2(tip - n.y * top / n.x, top);
    float d = min(segment(q, vec2(left, 0.0), vec2(left, top)), segment(q, vec2(left, top), shoulder));
    d = min(d, segment(q, shoulder, vec2(tip, 0.0)));
    bool inside = q.x > left && q.y < top && dot(q - vec2(tip, 0.0), n) < 0.0;
    return (inside ? -d : d) - r;
}

float triangle(vec2 p, vec2 b, float r)
{
    vec2 q = vec2(abs(p.x), p.y);
    vec2 n = normalize(vec2(2.0 * b.y, -b.x));
    vec2 apex = vec2(0.0, r / -n.y - b.y);
    float base = b.y - r;
    vec2 foot = vec2(n.y * (apex.y - base) / n.x, base);
    float d = min(segment(q, apex, foot), segment(q, vec2(0.0, base), foot));
    bool inside = q.y < base && dot(q - apex, n) < 0.0;
    return (inside ? -d : d) - r;
}

float diamond(vec2 p, vec2 b, float r)
{
    vec2 q = abs(p);
    vec2 n = normalize(b.yx);
    float c = b.x * n.x - r;
    float d = segment(q, vec2(c / n.x, 0.0), vec2(0.0, c / n.y));
    return (dot(q, n) < c ? -d : d) - r;
}

float ellipse(vec2 p, vec2 b)
{
    if (abs(b.x - b.y) < 0.01)
        return length(p) - b.x;
    vec2 q = abs(p) + 1e-3;
    float k = length(q / b);
    return k * (k - 1.0) / length(q / (b * b));
}

// Degrees clockwise from twelve o'clock, as a direction in local space.
vec2 clockDirection(float degrees)
{
    float a = radians(degrees);
    return vec2(sin(a), -cos(a));
}

float arc(vec2 p, vec2 b, float thickness, float start, float sweep)
{
    float halfWidth = 0.5 * thickness;
    float ring = abs(length(p) - min(b.x, b.y) + halfWidth) - halfWidth;
    if (sweep >= 360.0)
        return ring;
    vec2 u = clockDirection(start + 0.5 * sweep);
    vec2 q = vec2(abs(dot(p, vec2(-u.y, u.x))), dot(p, u));
    float a = radians(0.5 * sweep);
    return max(ring, q.x * cos(a) - q.y * sin(a));
}

float needle(vec2 p, vec2 b, float thickness, float angle, float tail)
{
    vec2 u = clockDirection(angle);
    float reach = min(b.x, b.y);
    float along = dot(p, u);
    float w = 0.5 * thickness;
    float half_ = mix(w, 0.3 * w, clamp(along / reach, 0.0, 1.0));
    return length(vec2(dot(p, vec2(-u.y, u.x)), along - clamp(along, w - tail * reach, reach - w))) - half_;
}

// Smooth noise on a line, 0 to 1, for a torn edge.
float roughness(float x, float seed)
{
    float i = floor(x);
    float f = fract(x);
    vec2 h = fract(sin(vec2(i, i + 1.0) * 127.1 + seed * 311.7) * 43758.547);
    return mix(h.x, h.y, f * f * (3.0 - 2.0 * f));
}

float torn(float x, float pitch, float seed)
{
    return 0.65 * roughness(x / pitch, seed) + 0.35 * roughness(2.7 * x / pitch, seed + 5.0);
}

// The offset of x from the middle of its cell, with a whole number of cells of about `pitch`.
float cell(float x, float halfLength, float pitch, out float width)
{
    float count = max(1.0, round(2.0 * halfLength / max(pitch, 1.0)));
    width = 2.0 * halfLength / count;
    float from = x + halfLength;
    return from - (clamp(floor(from / width), 0.0, count - 1.0) + 0.5) * width;
}

float scalloped(vec2 p, vec2 b, float pitch)
{
    // v_Radii are the scallops' depths on the top, right, bottom and left edges.
    vec2 lo = -b + v_Radii.wx;
    vec2 hi = b - v_Radii.yz;
    float d = box(p - 0.5 * (lo + hi), 0.5 * (hi - lo));
    float width;
    float along = cell(p.x, b.x, pitch, width);
    float r = 0.5 * width;
    if (v_Radii.x > 0.0)
        d = min(d, length(vec2(along, p.y + b.y - r)) - r);
    if (v_Radii.z > 0.0)
        d = min(d, length(vec2(along, p.y - b.y + r)) - r);
    along = cell(p.y, b.y, pitch, width);
    r = 0.5 * width;
    if (v_Radii.y > 0.0)
        d = min(d, length(vec2(p.x - b.x + r, along)) - r);
    if (v_Radii.w > 0.0)
        d = min(d, length(vec2(p.x + b.x - r, along)) - r);
    return d;
}

float perforated(vec2 p, vec2 b, float pitch)
{
    float d = box(p, b);
    float width;
    float along = cell(p.x, b.x, pitch, width);
    d = max(d, v_Radii.x - length(vec2(along, p.y + b.y)));
    d = max(d, v_Radii.z - length(vec2(along, p.y - b.y)));
    along = cell(p.y, b.y, pitch, width);
    d = max(d, v_Radii.y - length(vec2(p.x - b.x, along)));
    d = max(d, v_Radii.w - length(vec2(p.x + b.x, along)));
    return d;
}

float tornBox(vec2 p, vec2 b, float pitch)
{
    float wave = max(pitch, 1.0);
    float top = -b.y - p.y + v_Radii.x * torn(p.x, wave, 1.0);
    float right = p.x - b.x + v_Radii.y * torn(p.y, wave, 2.0);
    float bottom = p.y - b.y + v_Radii.z * torn(p.x, wave, 3.0);
    float left = -b.x - p.x + v_Radii.w * torn(p.y, wave, 4.0);
    return max(max(top, bottom), max(left, right));
}

float outline(vec2 p)
{
    vec2 b = v_SizeWidthDash.xy;
    int kind = int(v_Outline.x + 0.5);
    float size = v_Outline.y;
    float r = v_Radii.x;
    if (kind == OUTLINE_ROUNDED)
        return roundedBox(p, b);
    if (kind == OUTLINE_NOTCHED)
        return max(box(p, b), corner(p) - length(abs(p) - b));
    if (kind == OUTLINE_CUT)
        return max(box(p, b), (abs(p.x) - b.x + abs(p.y) - b.y + corner(p)) * 0.70710678);
    if (kind == OUTLINE_ARROW_RIGHT)
        return pointedBox(p, b, size, r);
    if (kind == OUTLINE_ARROW_LEFT)
        return pointedBox(vec2(-p.x, p.y), b, size, r);
    if (kind == OUTLINE_PENNANT)
        return pointedBox(p, b, -size, r);
    if (kind == OUTLINE_TRIANGLE)
        return triangle(p, b, r);
    if (kind == OUTLINE_DIAMOND)
        return diamond(p, b, r);
    if (kind == OUTLINE_ELLIPSE)
        return ellipse(p, b);
    if (kind == OUTLINE_ARC)
        return arc(p, b, size, v_Outline.z, v_Outline.w);
    if (kind == OUTLINE_NEEDLE)
        return needle(p, b, size, v_Outline.z, v_Outline.w);
    if (kind == OUTLINE_LINE)
    {
        vec2 end = max(b - 0.5 * size, vec2(0.0));
        return segment(p, -end, end) - 0.5 * size;
    }
    if (kind == OUTLINE_ARCHED)
    {
        // The plate, and a bell over the middle of its upper edge.
        float span = max(min(0.36 * b.x, 3.5 * size), 1e-3);
        float x = clamp(p.x / span, -1.0, 1.0);
        float slope = 0.5 * PI * size / span * sin(PI * x);
        float bell = (size * (0.5 - 0.5 * cos(PI * x)) - b.y - p.y) / sqrt(1.0 + slope * slope);
        float plate = roundedBox(p - vec2(0.0, 0.5 * size), b - vec2(0.0, 0.5 * size));
        return min(plate, max(max(bell, abs(p.x) - span), p.y));
    }
    if (kind == OUTLINE_GABLED)
    {
        vec2 n = normalize(vec2(size, -b.x));
        return max(box(p, b), dot(vec2(abs(p.x), p.y + b.y), n));
    }
    if (kind == OUTLINE_SCALLOPED)
        return scalloped(p, b, size);
    if (kind == OUTLINE_PERFORATED)
        return perforated(p, b, size);
    if (kind == OUTLINE_TAG)
    {
        // A cut plate with a round hole near its left end, for a string.
        float plate = max(box(p, b), (abs(p.x) - b.x + abs(p.y) - b.y + corner(p)) * 0.70710678);
        return max(plate, 0.5 * size - length(p - vec2(1.4 * size - b.x, 0.0)));
    }
    return tornBox(p, b, size);
}

void main()
{
    o_ViewNormal = vec2(-2.0);
    vec2 extent = v_SizeWidthDash.xy;
    vec2 uv = 0.5 + 0.5 * v_Local / extent;
    float icon = v_OffsetBlurIcon.w;
    if (icon >= 0.0)
    {
        vec2 tile = vec2(mod(icon, ATLAS_COLUMNS), floor(icon / ATLAS_COLUMNS));
        vec2 sampleUV = (tile + clamp(uv, 0.5 / 64.0, 63.5 / 64.0)) / ATLAS_COLUMNS;
        float distanceToStroke = (texture(u_Texture, sampleUV).r - 0.5) * 6.0;
        float aa = max(fwidth(uv.x), fwidth(uv.y)) * 24.0;
        float alpha = v_Fill.a * clamp(0.5 + distanceToStroke / aa, 0.0, 1.0);
        // v_Radii keeps a part of the icon's width (xy) and height (zw): the filled share of a counted figure.
        if (alpha <= 0.0 || any(lessThan(uv, v_Radii.xz)) || any(greaterThan(uv, v_Radii.yw)))
            discard;
        o_Color = vec4(v_Fill.rgb, alpha);
        o_EntityID = v_EntityID;
        return;
    }

    float d = outline(v_Local);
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

    float ramp = v_Material.w > 0.5 ? length(v_Local / extent) : uv.y;
    vec4 fill = mix(v_Fill, v_End, clamp(ramp, 0.0, 1.0));
    float tileSize = v_Material.x;
    if (tileSize > 0.0)
    {
        // v_Local's y points down and a texture's v points up: a file is loaded with its bottom row first.
        vec3 material = texture(u_Material, vec2(v_Local.x, -v_Local.y) / tileSize).rgb;
        // UI colours are display-encoded; an sRGB texture reads back as linear light.
        if (v_LineDepth.w > 0.5)
            material = oloLinearToSrgb(material);
        fill.rgb *= material;
    }
    float hatch = v_Material.y;
    if (abs(hatch) > 0.0)
    {
        // Diagonal strokes a quarter of the pitch wide, in the line's colour.
        float across = (v_Local.x + sign(hatch) * v_Local.y) * 0.70710678;
        float pitch = abs(hatch);
        float stroke = abs(fract(across / pitch) - 0.5) * pitch;
        float inkAA = max(fwidth(across), 0.001);
        fill.rgb = mix(fill.rgb, v_Line.rgb, v_Line.a * clamp(0.5 + (0.125 * pitch - stroke) / inkAA, 0.0, 1.0));
    }

    // Composite in premultiplied space, returning straight alpha to Renderer2D.
    float strokeAlpha = border * v_Border.a;
    float fillAlpha = (edge - strokeAlpha) * fill.a;
    float bodyAlpha = strokeAlpha + fillAlpha;
    vec3 rgb = v_Border.rgb * strokeAlpha + fill.rgb * fillAlpha;
    if (v_LineDepth.y > 0.0 && abs(hatch) <= 0.0)
    {
        // A painted line that follows the outline at a distance inside it.
        float line = v_Line.a * bodyAlpha * clamp(0.5 - (abs(d + v_LineDepth.x) - 0.5 * v_LineDepth.y) / aa, 0.0, 1.0);
        rgb = mix(rgb, v_Line.rgb * bodyAlpha, bodyAlpha > 0.0 ? line / bodyAlpha : 0.0);
    }
    float sheen = v_Material.z;
    if (sheen > 0.0 && bodyAlpha > 0.0)
    {
        // Light from the sky on the upper part, shade under the lower, a glint on edges facing up.
        float light = uv.y < 0.2 ? mix(0.34, 0.05, uv.y * 5.0) : 0.05 * (1.0 - smoothstep(0.2, 0.62, uv.y));
        float shade = 0.17 * clamp((uv.y - 0.62) / 0.38, 0.0, 1.0);
        float facing = clamp(-dFdy(d) / (abs(dFdy(v_Local.y)) > 1e-6 ? dFdy(v_Local.y) : 1.0), 0.0, 1.0);
        float glint = 0.5 * facing * clamp(0.5 - (abs(d + 1.3 * aa) - 0.6 * aa) / aa, 0.0, 1.0);
        rgb = mix(rgb, vec3(bodyAlpha), min(1.0, sheen * (light + glint)));
        rgb *= 1.0 - min(1.0, sheen * shade);
    }

    float alpha = bodyAlpha;
    float depth = v_LineDepth.z;
    if (depth > 0.0 && alpha < 1.0)
    {
        // The plate's thickness: the outline again, lower, in a dark shade of its rim.
        float under = outline(v_Local - vec2(0.0, depth));
        under = min(under, outline(v_Local - vec2(0.0, 0.5 * depth)));
        float underAlpha = (1.0 - alpha) * clamp(0.5 - under / aa, 0.0, 1.0) * max(v_Border.a, v_Fill.a);
        rgb += 0.32 * v_Border.rgb * underAlpha;
        alpha += underAlpha;
    }
    if (v_Shadow.a > 0.0 && alpha < 1.0)
    {
        float blur = max(0.5 * aa, v_OffsetBlurIcon.z);
        float shadow = 1.0 - smoothstep(-blur, blur, outline(v_Local - v_OffsetBlurIcon.xy));
        float shadowAlpha = (1.0 - alpha) * v_Shadow.a * shadow;
        rgb += v_Shadow.rgb * shadowAlpha;
        alpha += shadowAlpha;
    }
    if (alpha <= 0.0)
        discard;
    o_Color = vec4(rgb / alpha, alpha);
    o_EntityID = edge > 0.5 ? v_EntityID : -1;
}
