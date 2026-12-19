#version 450
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;

layout(push_constant) uniform PushConstants {
    float uTime;
    float uWidth;
    float uHeight;
    float uQuality; /* 1.0 = normal (FurMark Knot), 2.0 = high, 3.0 = extreme */
} pc;

/* Fast 3D hash + value noise for procedural golden fur turbulence */
float hash31(vec3 p) {
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.x + p.y) * p.z);
}

float noise3(vec3 p) {
    vec3 i = floor(p);
    vec3 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);

    float n000 = hash31(i + vec3(0.0, 0.0, 0.0));
    float n100 = hash31(i + vec3(1.0, 0.0, 0.0));
    float n010 = hash31(i + vec3(0.0, 1.0, 0.0));
    float n110 = hash31(i + vec3(1.0, 1.0, 0.0));
    float n001 = hash31(i + vec3(0.0, 0.0, 1.0));
    float n101 = hash31(i + vec3(1.0, 0.0, 1.0));
    float n011 = hash31(i + vec3(0.0, 1.0, 1.0));
    float n111 = hash31(i + vec3(1.0, 1.0, 1.0));

    float nx00 = mix(n000, n100, f.x);
    float nx10 = mix(n010, n110, f.x);
    float nx01 = mix(n001, n101, f.x);
    float nx11 = mix(n011, n111, f.x);
    float nxy0 = mix(nx00, nx10, f.y);
    float nxy1 = mix(nx01, nx11, f.y);
    return mix(nxy0, nxy1, f.z);
}

float fbmFur(vec3 p, int octaves) {
    float v = 0.0;
    float a = 0.5;
    mat3 rot = mat3(
         0.80,  0.60,  0.00,
        -0.60,  0.80,  0.00,
         0.00,  0.00,  1.00
    );
    for (int i = 0; i < octaves; i++) {
        v += a * noise3(p);
        p = rot * (p * 2.07 + vec3(1.3, 0.7, 2.1));
        a *= 0.5;
    }
    return v;
}

mat2 rot2(float a) {
    float c = cos(a), s = sin(a);
    return mat2(c, -s, s, c);
}

/* Signed distance to a twisted (2,3) trefoil torus knot + swirling fur tunnel */
float sdFurKnot(vec3 p, float t, out vec3 furCoord) {
    vec3 q = p;
    q.xz = rot2(t * 0.55) * q.xz;
    q.yz = rot2(t * 0.37) * q.yz;

    /* Trefoil torus-knot folding */
    float ang = atan(q.y, q.x);
    vec2 cp = vec2(length(q.xy) - 1.15, q.z);
    float twist = ang * 1.5 + t * 0.7;
    cp = rot2(twist) * cp;
    cp.x = abs(cp.x) - 0.34;

    /* Cross-section with spiral ridges */
    float r = length(cp);
    float tubeAng = atan(cp.y, cp.x);
    float braid = sin(tubeAng * 5.0 + ang * 4.0 - t * 2.5) * 0.045;
    float dKnot = r - (0.30 + braid);

    /* Swirling tunnel ring around the knot (FurMark signature backdrop) */
    float dRing = abs(length(vec2(length(q.xy) - 1.75, q.z * 0.65)) - 0.42) - 0.14;
    float d = min(dKnot, dRing + 0.18);

    furCoord = vec3(ang * 3.0, tubeAng * 2.5, r * 6.0) + vec3(0.0, t * 0.8, -t * 0.5);
    return d;
}

vec3 firePalette(float x) {
    vec3 c0 = vec3(0.04, 0.015, 0.005);
    vec3 c1 = vec3(0.55, 0.16,  0.01);
    vec3 c2 = vec3(0.95, 0.56,  0.08);
    vec3 c3 = vec3(1.00, 0.90,  0.48);
    if (x < 0.33) return mix(c0, c1, x / 0.33);
    if (x < 0.72) return mix(c1, c2, (x - 0.33) / 0.39);
    return mix(c2, c3, clamp((x - 0.72) / 0.28, 0.0, 1.0));
}

void main() {
    vec2 uv = (vUV * 2.0 - 1.0);
    uv.x *= pc.uWidth / max(pc.uHeight, 1.0);

    float t = pc.uTime;
    int maxSteps = (pc.uQuality > 2.5) ? 72 : ((pc.uQuality > 1.5) ? 56 : 44);
    int furOctaves = (pc.uQuality > 2.5) ? 6 : ((pc.uQuality > 1.5) ? 5 : 4);
    int shellSteps = (pc.uQuality > 2.5) ? 16 : ((pc.uQuality > 1.5) ? 12 : 10);

    vec3 ro = vec3(0.0, 0.0, 3.35);
    vec3 rd = normalize(vec3(uv, -1.65));

    /* Volumetric FurMark knot + fur shell accumulation */
    vec3 accum = vec3(0.0);
    float trans = 1.0;
    float dist = 0.2;
    vec3 furC = vec3(0.0);

    /* Swirling fiery tunnel glow in background */
    float rad = length(uv);
    float swirlAng = atan(uv.y, uv.x) + 1.8 / (rad + 0.35) - t * 0.9;
    float bgFur = fbmFur(vec3(cos(swirlAng) * 2.4, sin(swirlAng) * 2.4, rad * 3.8 - t * 1.1), furOctaves);
    vec3 bgCol = firePalette(clamp(bgFur * 1.15 - rad * 0.28 + 0.15, 0.0, 1.0)) * (0.45 + 0.55 * exp(-rad * 0.7));

    /* Primary raymarch to find fur shell entry + dense volumetric fur integration */
    for (int i = 0; i < maxSteps; i++) {
        vec3 p = ro + rd * dist;
        float d = sdFurKnot(p, t, furC);
        if (d < 0.24) {
            /* Inside fur shell volume: march dense anisotropic fur strands */
            float shellStep = 0.032;
            for (int s = 0; s < shellSteps; s++) {
                vec3 sp = ro + rd * dist;
                float sd = sdFurKnot(sp, t, furC);
                if (sd > 0.26) break;
                /* Domain-warped 3D fur turbulence */
                vec3 warp = vec3(
                    fbmFur(furC * 1.15 + vec3(0.0, 1.7, 0.0), 3),
                    fbmFur(furC * 1.15 + vec3(5.2, 1.3, 2.8), 3),
                    fbmFur(furC * 1.15 + vec3(2.1, 8.4, 1.9), 3)
                );
                float fur = fbmFur(furC * 2.3 + warp * 1.85, furOctaves);
                float shellDepth = clamp(1.0 - max(sd, 0.0) / 0.24, 0.0, 1.0);
                float strand = smoothstep(0.32, 0.78, fur) * shellDepth;

                /* Approximate directional lighting along fur shell */
                float light = clamp(0.38 + 0.62 * dot(normalize(sp + vec3(0.001)), normalize(vec3(0.55, 0.75, 0.85))), 0.0, 1.0);
                float rim = pow(clamp(1.0 - abs(dot(normalize(sp + vec3(0.001)), rd)), 0.0, 1.0), 2.2);
                float heat = clamp(strand * 0.85 + light * 0.35 + rim * 0.45 + (sd < 0.02 ? 0.25 : 0.0), 0.0, 1.0);
                vec3 col = firePalette(heat) * (0.75 + 0.9 * light + 0.65 * rim);

                float alpha = clamp(strand * 0.34 + (sd < 0.0 ? 0.55 : 0.0), 0.0, 0.85);
                accum += trans * col * alpha;
                trans *= (1.0 - alpha);
                if (trans < 0.03) break;
                dist += shellStep;
            }
            if (trans < 0.03) break;
        }
        dist += max(abs(d) * 0.65, 0.045);
        if (dist > 6.5) break;
    }

    vec3 finalCol = accum + trans * bgCol;
    /* Subtle fiery vignette + ACES-like tone mapping */
    finalCol = (finalCol * (2.51 * finalCol + 0.03)) / (finalCol * (2.43 * finalCol + 0.59) + 0.14);
    finalCol = pow(clamp(finalCol, 0.0, 1.0), vec3(1.0 / 1.15));
    outColor = vec4(finalCol, 1.0);
}
