// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#version 450

layout (location = 0) in vec2 uv;
layout (location = 0) out vec4 color;

layout (binding = 0) uniform sampler2D texSampler;

layout (push_constant) uniform settings {
    float gamma;
    bool hdr;
    bool srgb_input;
    float hdr_peak; // bbport: nits the display shows at most (0: the picture as it is)
    float hdr_gain; // bbport: brightness factor
    uint downscale; // bbport: 1 = a picture larger than the output is averaged over each pixel's area
} pp;

// SMPTE ST 2084 (PQ): code value <-> nits
const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
vec3 pq_to_nits(vec3 e) {
    const vec3 p = pow(clamp(e, 0.0, 1.0), vec3(1.0 / m2));
    return 10000.0 * pow(max(p - c1, 0.0) / (c2 - c3 * p), vec3(1.0 / m1));
}
vec3 nits_to_pq(vec3 l) {
    const vec3 y = pow(clamp(l / 10000.0, 0.0, 1.0), vec3(m1));
    return pow((c1 + c2 * y) / (1.0 + c3 * y), vec3(m2));
}

// The game's PQ picture scaled, then rolled off above 75% of the peak so that nothing past the
// display's brightest clips (the brightest channel decides, so hues stay).
vec3 fit_hdr(vec3 e) {
    vec3 l = pq_to_nits(e) * pp.hdr_gain;
    if (pp.hdr_peak > 0.0) {
        const float peak = pp.hdr_peak, knee = 0.75 * peak;
        const float m = max(max(l.r, l.g), l.b);
        if (m > knee) {
            const float fitted = knee + (peak - knee) * (1.0 - exp(-(m - knee) / (peak - knee)));
            l *= fitted / m;
        }
    }
    return nits_to_pq(l);
}

const float cutoff = 0.0031308, a = 1.055, b = 0.055, d = 12.92;
vec3 gamma(vec3 rgb) {
    return mix(
        a * pow(rgb, vec3(1.0 / (2.4 + 1.0 - pp.gamma))) - b,
        d * rgb / pp.gamma,
        lessThan(rgb, vec3(cutoff))
    );
}

// Exact inverse of gamma() at unit gamma, for buffers that are sRGB encoded but must be sampled
// through a UNORM view because Vulkan has no sRGB variant of the 10-bit format.
vec3 degamma(vec3 rgb) {
    return mix(
        pow(max(rgb + b, 0.0) / a, vec3(2.4)),
        rgb / d,
        lessThan(rgb, vec3(d * cutoff))
    );
}

// Exact inverse of degamma(), to give the averaged picture back its sRGB encoding.
vec3 regamma(vec3 rgb) {
    return mix(a * pow(max(rgb, 0.0), vec3(1.0 / 2.4)) - b, d * rgb, lessThan(rgb, vec3(cutoff)));
}

// bbport: a picture larger than the output (render resolution above the output: supersampling)
// is averaged over the area each output pixel covers, in linear light, and given back its own
// encoding. One bilinear tap, as before, reads only the 2x2 texels nearest to the pixel's centre:
// at 2160p to 1440p (1.5 texels a pixel) parts of the picture are never read and thin edges
// shimmer. The footprint is the box of `ratio` texels around the centre; each texel weighs the
// part of it inside the box.
const int MAX_TEXELS = 8; // per axis: a ratio of up to 7 (larger ones are clamped)
vec4 area_average(vec2 ratio) {
    const ivec2 size = textureSize(texSampler, 0);
    const vec2 r = min(ratio, vec2(MAX_TEXELS - 1));
    const vec2 lo = uv * vec2(size) - 0.5 * r, hi = lo + r;
    const ivec2 first = ivec2(floor(lo)), last = ivec2(ceil(hi)) - 1;
    vec4 sum = vec4(0.0);
    float total = 0.0;
    for (int y = 0; y < MAX_TEXELS; ++y) {
        const int ty = first.y + y;
        if (ty > last.y) break;
        const float wy = min(hi.y, float(ty + 1)) - max(lo.y, float(ty));
        for (int x = 0; x < MAX_TEXELS; ++x) {
            const int tx = first.x + x;
            if (tx > last.x) break;
            const float w = wy * (min(hi.x, float(tx + 1)) - max(lo.x, float(tx)));
            vec4 c = texelFetch(texSampler, clamp(ivec2(tx, ty), ivec2(0), size - 1), 0);
            if (pp.hdr) c.rgb = pq_to_nits(c.rgb);
            else if (pp.srgb_input) c.rgb = degamma(c.rgb);
            sum += w * c;
            total += w;
        }
    }
    vec4 c = sum / max(total, 1e-6);
    if (pp.hdr) c.rgb = nits_to_pq(c.rgb);
    else if (pp.srgb_input) c.rgb = regamma(c.rgb);
    return c;
}

void main() {
    // texels of the input per output pixel (the full-screen triangle maps uv linearly)
    const vec2 ratio = abs(vec2(dFdx(uv.x), dFdy(uv.y))) * vec2(textureSize(texSampler, 0));
    vec4 color_linear = pp.downscale != 0u && max(ratio.x, ratio.y) > 1.01
                            ? area_average(ratio)
                            : texture(texSampler, uv);
    if (pp.hdr) {
        color = color_linear;
        if (pp.hdr_peak > 0.0 || pp.hdr_gain != 1.0) {
            color.rgb = fit_hdr(color_linear.rgb);
        }
    } else {
        if (pp.srgb_input) color_linear.rgb = degamma(color_linear.rgb);
        color = vec4(gamma(color_linear.rgb), color_linear.a);
    }
}
