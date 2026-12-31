#version 450
// Sharp anti-aliased Lanczos2 downscaler for non-integer downscale ratios (e.g. 4K -> 1440p, 1440p -> 1080p).
// Uses exact integer texelFetch for ratios <= 2.0 to avoid double-bilinear blur, with local min/max anti-ringing
// clamping so crisp text/edges never get Lanczos halos.
layout(set = 0, binding = 0) uniform sampler2D source;
layout(push_constant) uniform Constants {
    vec4 src;    // largura, altura, 1 / largura, 1 / altura da imagem
    vec4 dst;    // largura e altura da area na janela, escala x e y (imagem / area, >= 1)
    vec4 unused0, unused1;
    vec2 origin; // canto da area na janela
} pc;

layout(location = 0) out vec4 color;

float Lanczos2(float x) {
    float ax = abs(x);
    if (ax < 1e-4) {
        return 1.0;
    }
    if (ax >= 2.0) {
        return 0.0;
    }
    float pix = 3.14159265359 * ax;
    return (sin(pix) / pix) * (sin(pix * 0.5) / (pix * 0.5));
}

void main() {
    vec2 p = (gl_FragCoord.xy - pc.origin) / pc.dst.xy;   // 0..1 na area
    vec2 center = p * pc.src.xy;                          // em pixels da imagem
    vec2 scale = max(pc.dst.zw, vec2(1.0));
    vec2 inv_scale = 1.0 / scale;
    ivec2 max_texel = max(ivec2(pc.src.xy) - ivec2(1), ivec2(0));

    vec3 sum = vec3(0.0);
    float total = 0.0;
    vec3 lo = vec3(1e9);
    vec3 hi = vec3(-1e9);

    if (scale.x <= 2.01 && scale.y <= 2.01) {
        // Exact texel centers (<= 8x8 taps): eliminates hardware bilinear pre-blur on 4K->1440p / 1440p->1080p.
        vec2 radius = scale * 2.0;
        ivec2 p0 = ivec2(floor(center - radius));
        ivec2 p1 = min(ivec2(ceil(center + radius)) - ivec2(1), p0 + ivec2(7));
        for (int y = p0.y; y <= p1.y; ++y) {
            float dy = (float(y) + 0.5) - center.y;
            float wy = Lanczos2(dy * inv_scale.y);
            if (wy == 0.0) {
                continue;
            }
            bool near_y = abs(dy) <= scale.y;
            int cy = clamp(y, 0, max_texel.y);
            for (int x = p0.x; x <= p1.x; ++x) {
                float dx = (float(x) + 0.5) - center.x;
                float w = Lanczos2(dx * inv_scale.x) * wy;
                if (w == 0.0) {
                    continue;
                }
                vec3 s = texelFetch(source, ivec2(clamp(x, 0, max_texel.x), cy), 0).rgb;
                sum += s * w;
                total += w;
                if (near_y && abs(dx) <= scale.x) {
                    lo = min(lo, s);
                    hi = max(hi, s);
                }
            }
        }
    } else {
        // Large downscale ratios (> 2x, e.g. 4K -> 720p): 8x8 Lanczos2 taps with hardware filtering.
        vec2 radius = min(scale * 1.5, vec2(6.0));
        ivec2 taps = ivec2(min(ceil(radius * 2.0), vec2(8.0)));
        for (int y = 0; y < taps.y; ++y) {
            float oy = ((float(y) + 0.5) / float(taps.y) * 2.0 - 1.0) * radius.y;
            float wy = Lanczos2(oy * inv_scale.y);
            bool near_y = abs(oy) <= scale.y;
            for (int x = 0; x < taps.x; ++x) {
                float ox = ((float(x) + 0.5) / float(taps.x) * 2.0 - 1.0) * radius.x;
                float w = Lanczos2(ox * inv_scale.x) * wy;
                vec3 s = texture(source, (center + vec2(ox, oy)) * pc.src.zw).rgb;
                sum += s * w;
                total += w;
                if (near_y && abs(ox) <= scale.x) {
                    lo = min(lo, s);
                    hi = max(hi, s);
                }
            }
        }
    }

    vec3 out_rgb = sum / max(total, 1e-5);
    if (hi.x >= lo.x) {
        out_rgb = clamp(out_rgb, lo, hi);
    }
    color = vec4(out_rgb, 1.0);
}
