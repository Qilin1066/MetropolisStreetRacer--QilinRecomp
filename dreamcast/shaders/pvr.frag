#version 450
#extension GL_GOOGLE_include_directive : require
#include "sort_node.glsl"
#ifdef POST_DEPTH_COVERAGE
#extension GL_ARB_post_depth_coverage : require
layout(post_depth_coverage) in;
#endif
// The PowerVR2's texture and shading processor for one polygon: the texture,
// combined with the base colour as the TSP word's shading instruction says,
// plus the offset (specular) colour.
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_base;
layout(location = 2) in vec4 v_offset;

layout(set = 0, binding = 0) uniform sampler2D tex;

// The frame's buffer (renderer.cpp's frame_data): the translucent modifier
// volumes' count, the shadow's factor, the depth scale and the picture's
// pixels per scene pixel; the table fog's colour (FOG_COL_RAM), density
// (FOG_DENSITY as a number) and table (FOG_TABLE's 128 entries), vertex
// fog's colour (FOG_COL_VERT) and the colour clamp's bounds (FOG_CLAMP_MAX,
// FOG_CLAMP_MIN); then each
// translucent modifier volume's bounds on screen (scene pixels) and its
// triangles; the triangles, three corners of x, y (scene pixels) and z (1/w),
// the first corner's fourth word the triangle's user tile clip.
struct Volume {
    vec4 box;     // x0, y0, x1, y1
    uvec4 range;  // first triangle, count (bit 31: an exclusion volume), tree root/end (vec4 offsets)
};
layout(std430, set = 1, binding = 0) readonly buffer Volumes {
    uint count;
    uint unused;
    float shade;
    float depth_scale;
    float pixel_scale;
    float widen;      // the world drawn this much wider (renderer.hpp, Source::widen): the volumes' x times it
    float pixel_scale_x;
    float unused2;
    vec4 fog_colour;
    vec4 fog_vertex_colour;
    vec4 clamp_max;
    vec4 clamp_min;
    float fog_density;
    float unused3[3];
    uint fog_table[128];
    Volume volume[64];
    // Each triangle: conservative xy bounds, then the original three corners.
    vec4 corner[];
} volumes;

// Inside a volume: an odd number of its faces in front of the pixel at its
// own depth (z = 1/w, larger is nearer), as the hardware tests each pixel of
// a translucent polygon against the translucent modifier volumes. An
// exclusion volume's area is what lies outside it.
bool in_volume(vec2 p, float depth) {
    for (uint v = 0u; v < volumes.count; ++v) {
        const vec4 b = volumes.volume[v].box;
        const bool exclusion = (volumes.volume[v].range.y & 0x80000000u) != 0u;
        if (p.x < b.x || p.y < b.y || p.x > b.z || p.y > b.w) {
            if (exclusion) return true;
            continue;
        }
        bool inside = false;
        uint node = volumes.volume[v].range.z;
        const uint end = volumes.volume[v].range.w;
        while (node < end) {
            const vec4 box = volumes.corner[node];
            const uvec4 branch = floatBitsToUint(volumes.corner[node + 1u]);
            if (p.x < box.x || p.y < box.y || p.x > box.z || p.y > box.w) {
                node = branch.x;
                continue;
            }
            node = branch.z == 0u ? node + 2u : branch.x;
            const uint first = branch.y, n = branch.z;
            for (uint t = first; t < first + n; ++t) {
                // Most faces in a volume do not cover this pixel. Reject them
                // before loading three corners and evaluating barycentrics.
                const vec4 bounds = volumes.corner[4u * t];
                if (p.x < bounds.x || p.y < bounds.y || p.x > bounds.z || p.y > bounds.w) continue;
                // The triangle's user tile clip (renderer.cpp): it counts only inside (2) or outside (3) it.
                const uint clip = floatBitsToUint(volumes.corner[4u * t + 1u].w);
                if ((clip >> 20) >= 2u) {
                    const vec2 lo = vec2(float(clip >> 14 & 63u), float(clip >> 10 & 15u)) * 32.0;
                    const vec2 hi = vec2(float((clip >> 4 & 63u) + 1u), float((clip & 15u) + 1u)) * 32.0;
                    const bool in_clip = p.x >= lo.x && p.y >= lo.y && p.x < hi.x && p.y < hi.y;
                    if (in_clip != ((clip >> 20) == 2u)) continue;
                }
                const vec3 a = volumes.corner[4u * t + 1u].xyz, b1 = volumes.corner[4u * t + 2u].xyz, c = volumes.corner[4u * t + 3u].xyz;
                const float area = (b1.x - a.x) * (c.y - a.y) - (b1.y - a.y) * (c.x - a.x);
                if (area == 0.0) continue;
                const float w0 = ((b1.x - p.x) * (c.y - p.y) - (b1.y - p.y) * (c.x - p.x)) / area;
                const float w1 = ((c.x - p.x) * (a.y - p.y) - (c.y - p.y) * (a.x - p.x)) / area;
                const float w2 = 1.0 - w0 - w1;
                if (w0 < 0.0 || w1 < 0.0 || w2 < 0.0) continue;
                const float z = (w0 * a.z + w1 * b1.z + w2 * c.z) * volumes.depth_scale;
                if (z > depth) inside = !inside;
            }
        }
        if (inside != exclusion) return true;
    }
    return false;
}

// Table fog's value for a pixel at depth z (1/w), 0 to 1: the coefficient,
// FOG_DENSITY times 1/w, picks an entry by its exponent and the top 4 bits of
// its mantissa (16 entries an octave from 1, clamped to the table), and the
// value goes from the entry's high byte to its low byte by the mantissa's
// next bits. Our own definition, from what the emulator's pictures show
// (tools/dcref, --fog; renderer.cpp's table_fog is the same in C++).
float table_fog(float z) {
    const float coef = volumes.fog_density * z;
    if (!(coef >= 1.0)) return float(volumes.fog_table[0] >> 8 & 255u) / 255.0;
    int index = 127;
    float frac = 1.0;
    if (coef < 256.0) {
        int e;
        const float steps = (frexp(coef, e) * 2.0 - 1.0) * 16.0;
        index = 16 * (e - 1) + int(steps), frac = fract(steps);
    }
    const uint t = volumes.fog_table[index];
    return mix(float(t >> 8 & 255u), float(t & 255u), frac) / 255.0;
}

#ifdef SORTED
// The translucent list in auto-sort mode: each fragment, its colour finished
// but not blended, goes onto its pixel's list (head: the pixel's newest
// node; a node: the colour, the depth, the blend factors and the draw's
// place in the order sent, the next node), and sort.comp blends each
// pixel's list from the farthest. The opaque scene's depth is tested first,
// so a fragment behind it is never added.
layout(early_fragment_tests) in;
layout(std430, set = 1, binding = 1) coherent buffer Heads { uint head[]; } heads;
layout(std430, set = 1, binding = 2) coherent buffer Nodes {
    uint spill_count;
    uint capacity;
    uint width;
    uint samples;
    uvec2 origin;
    uint first_slots;
    uint padding;
    SortNode node[];
} nodes;
#endif

layout(push_constant) uniform Push {
    vec4 screen;
    uint flags;       // bit 0 textured, 1 offset colour, 2 use alpha, 3 ignore the texture's alpha, 4-5 the shading instruction,
                      // 6 darken inside a translucent modifier volume, 7 table fog, 8 and 9 drawn only outside or inside
                      // the translucent modifier volumes, 10-11 the user tile clip (2 inside, 3 outside), 12 vertex fog,
                      // 13 the fog table's second mode, 14 the colour clamp, 15 a bump map, 16-19 the mip-map D adjust
                      // in quarters where the sampler can't have it (Metal), else 0
    float alpha_ref;  // punch-through: texels below it are dropped
    uint sort_word;   // SORTED: blend factors (31-26), draw order (17-0); coverage is added in bits 25-18
    float shift;      // the draw's x on screen: x times screen.w plus this (pvr.vert)
    vec4 clip;        // the user tile clip: x0, y0, x1, y1 in scene pixels (x1, y1 excluded)
} push;

layout(location = 0) out vec4 colour;

void main() {
    // In the game's own pixels: the draw's (its user tile clip's), and the
    // world's (the modifier volumes', widened with it).
    const vec2 on_screen = gl_FragCoord.xy / vec2(volumes.pixel_scale_x, volumes.pixel_scale);
    const vec2 p = vec2((on_screen.x - push.shift) / push.screen.w, on_screen.y);
    const vec2 world = vec2(on_screen.x / volumes.widen, on_screen.y);
    const uint clip = (push.flags >> 10) & 3u;
    if (clip >= 2u) {
        const bool inside = p.x >= push.clip.x && p.y >= push.clip.y && p.x < push.clip.z && p.y < push.clip.w;
        if (inside != (clip == 2u)) discard;
    }
    // A two-volume polygon's volumes, each on its own side of the translucent modifier volumes.
    if ((push.flags & 0x300u) != 0u && in_volume(world, gl_FragCoord.z) != ((push.flags & 0x200u) != 0u)) discard;
    vec4 base = v_base;
    if ((push.flags & 4u) == 0u) base.a = 1.0;
    vec4 c = base;
    if ((push.flags & 1u) != 0u) {
        const uint d_adjust = (push.flags >> 16) & 15u;
        vec4 t = texture(tex, v_uv, d_adjust == 0u ? 0.0 : log2(float(d_adjust) / 4.0));
        if ((push.flags & 0x8000u) != 0u) {
            // A bump map: the texel's S (green, the elevation, 0 to a right
            // angle) and R (red, the rotation, a whole turn) lit by the offset
            // colour's K1 (alpha), K2 (red), K3 (green) and Q (blue, the
            // light's rotation): K1 + K2 sin S + K3 cos S cos(R - Q), an
            // intensity in the alpha, the colour white.
            const float s_angle = t.g * (255.0 / 256.0) * 1.5707963;
            const float r_angle = t.r * (255.0 / 256.0) * 6.2831853;
            const float q_angle = v_offset.b * (255.0 / 256.0) * 6.2831853;
            const float i = v_offset.a + v_offset.r * sin(s_angle) + v_offset.g * cos(s_angle) * cos(r_angle - q_angle);
            t = vec4(1.0, 1.0, 1.0, clamp(i, 0.0, 1.0));
        }
        if ((push.flags & 8u) != 0u) t.a = 1.0;
        switch ((push.flags >> 4) & 3u) {
        case 0u: c = t; break;                                              // decal
        case 1u: c = vec4(base.rgb * t.rgb, t.a); break;                    // modulate
        case 2u: c = vec4(mix(base.rgb, t.rgb, t.a), base.a); break;        // decal alpha
        default: c = base * t; break;                                       // modulate alpha
        }
        if ((push.flags & 0x8002u) == 2u) c.rgb += v_offset.rgb;  // (a bump map's offset colour is its light)
    }
    c = clamp(c, 0.0, 1.0);
    if ((push.flags & 64u) != 0u && in_volume(world, gl_FragCoord.z)) c.rgb *= volumes.shade;
    // The colour clamp (the TSP word's bit 21), before the fog.
    if ((push.flags & 0x4000u) != 0u) c = clamp(c, volumes.clamp_min, volumes.clamp_max);
    // Fog. gl_FragCoord.w is 1 / the clip w, which pvr.vert makes the
    // vertex's z: the pixel's 1/w. Vertex fog takes its value from the offset
    // colour's alpha; the table's second mode gives the fog colour, with the
    // table's value as its alpha.
    if ((push.flags & 128u) != 0u) c.rgb = mix(c.rgb, volumes.fog_colour.rgb, table_fog(gl_FragCoord.w));
    else if ((push.flags & 0x1000u) != 0u) c.rgb = mix(c.rgb, volumes.fog_vertex_colour.rgb, clamp(v_offset.a, 0.0, 1.0));
    else if ((push.flags & 0x2000u) != 0u) c = vec4(volumes.fog_colour.rgb, table_fog(gl_FragCoord.w));
#ifdef PUNCH_THROUGH
    if (c.a < push.alpha_ref) discard;
    c.a = 1.0;
#endif
#ifdef SORTED
    // Shared triangle edges cover disjoint MSAA samples, not two complete
    // pixels. Preserve that mask for the per-sample blend in sort.comp.
#ifdef PER_SAMPLE
    // Run once for each sample, each adding only its own: an Apple M1 does so
    // under MSAA whether asked or not, and every run then added the whole
    // pixel's coverage (blended twice at 2x, four times at 4x).
    const uint coverage = uint(gl_SampleMaskIn[0]) & (1u << gl_SampleID);
#else
    const uint coverage = uint(gl_SampleMaskIn[0]) & 255u;
#endif
    if (coverage == 0u || gl_HelperInvocation) return;
    const uvec2 pixel_in_clip = uvec2(gl_FragCoord.xy) - nodes.origin;
    const uint pixel = pixel_in_clip.y * nodes.width + pixel_in_clip.x;
    uint n = pixel;
    // Heads and links are a node's index plus one, 0 for none. The maximum
    // takes an empty head for the pixel's own first node and leaves any other
    // as it is: that is the same node, or a spilled one, whose index is higher.
    // Not atomicCompSwap: Metal has only the weak one, which MoltenVK's shader
    // repeats until it succeeds, and with MSAA on an Apple M1 it never did
    // (the GPU hung and the device was lost).
    uint next = atomicMax(heads.head[pixel], n + 1u);
    if (next != 0u) {
        n = nodes.first_slots + atomicAdd(nodes.spill_count, 1u);
        if (n >= nodes.capacity) return;  // grow the spill pool for the next frame
        next = atomicExchange(heads.head[pixel], n + 1u);
    }
    // No fragment reads another fragment's node. The render-to-compute
    // barrier publishes the node contents before sort.comp follows the links.
    const vec4 source = clamp(c, 0.0, 1.0);
    nodes.node[n] = SortNode(packHalf2x16(source.rg), packHalf2x16(source.ba),
                             gl_FragCoord.z, push.sort_word | (coverage << 18), next);
    colour = vec4(0.0);  // not written (the pipeline's mask)
#else
    colour = c;
#endif
}
