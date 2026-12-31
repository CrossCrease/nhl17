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
    float edge_radius;
} pp;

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

float luma(vec3 c) {
    return dot(c, vec3(0.25, 0.5, 0.25));
}

vec3 resolveEdge(vec3 center, vec2 stepUV) {
    vec2 radius = stepUV * 1.38;
    float nw = luma(textureLod(texSampler, uv - radius, 0.0).rgb);
    float se = luma(textureLod(texSampler, uv + radius, 0.0).rgb);
    float ne = luma(textureLod(texSampler, uv + radius * vec2(1, -1), 0.0).rgb);
    float sw = luma(textureLod(texSampler, uv + radius * vec2(-1, 1), 0.0).rgb);
    float lo = min(min(nw, se), min(ne, sw));
    float hi = max(max(nw, se), max(ne, sw));
    float span = hi - lo;
    if (span < max(0.045, 0.18 * hi)) return center;

    vec2 gradient = vec2(ne + se - nw - sw, sw + se - nw - ne);
    float n = luma(textureLod(texSampler, uv - vec2(0, radius.y), 0.0).rgb);
    float s = luma(textureLod(texSampler, uv + vec2(0, radius.y), 0.0).rgb);
    float w = luma(textureLod(texSampler, uv - vec2(radius.x, 0), 0.0).rgb);
    float e = luma(textureLod(texSampler, uv + vec2(radius.x, 0), 0.0).rgb);
    gradient += 2.0 * vec2(e - w, s - n);
    float power = dot(gradient, gradient);
    if (power < 0.25 * span * span) return center;

    vec2 tangent = vec2(-gradient.y, gradient.x) * inversesqrt(power);
    float slope = 0.32 + 0.68 * smoothstep(0.0, 0.16, abs(tangent.x * tangent.y));

    vec2 delta = tangent * stepUV * 1.65;
    vec3 left = textureLod(texSampler, uv - delta, 0.0).rgb;
    vec3 right = textureLod(texSampler, uv + delta, 0.0).rgb;
    vec3 along = (sqrt(max(left, 0.0)) + sqrt(max(right, 0.0))) * 0.5;
    float change = abs(luma(along * along) - luma(center)) / span;
    float weight = slope * (1.0 - smoothstep(0.48, 0.94, change));
    vec3 filtered = mix(sqrt(max(center, 0.0)), along, 0.72 * weight);
    filtered *= filtered;
    float x = clamp((luma(filtered) - lo) / span, 0.0, 1.0);
    float correction = (smoothstep(0.0, 1.0, x) - x) * span;
    return clamp(filtered + 0.28 * weight * correction, min(center, min(left, right)),
                 max(center, max(left, right)));
}

void main() {
    vec4 color_linear = texture(texSampler, uv);
    if (pp.edge_radius > 0.0) {
        vec2 stepUV = pp.edge_radius / vec2(textureSize(texSampler, 0));
        color_linear.rgb = resolveEdge(color_linear.rgb, stepUV);
    }
    if (pp.hdr) {
        color = color_linear;
    } else {
        if (pp.srgb_input) color_linear.rgb = degamma(color_linear.rgb);
        color = vec4(gamma(color_linear.rgb), color_linear.a);
    }
}
