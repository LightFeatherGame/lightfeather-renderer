#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <windows.h>
#include <d3dcompiler.h>
#include <dxgi1_3.h>
#include <dxgi1_5.h>

namespace lightfeather {
namespace {
// ------------------------------------------------------------
// 2D pipeline: textured tiles for UI, shapes and DirectWrite glyphs
// ------------------------------------------------------------
const char* kShaderSource = R"(
Texture2D g_texture : register(t0);
SamplerState g_sampler : register(s0);
struct VSInput {
    float2 pos : POSITION;
    float2 uv : TEXCOORD0;
    float4 col : COLOR;
};
struct PSInput {
    float4 pos : SV_POSITION;
    float2 uv : TEXCOORD0;
    float4 col : COLOR;
};
PSInput VSMain(VSInput input) {
    PSInput o;
    o.pos = float4(input.pos, 0.0f, 1.0f);
    o.uv = input.uv;
    o.col = input.col;
    return o;
}
float4 PSMain(PSInput input) : SV_TARGET {
    return g_texture.Sample(g_sampler, input.uv) * input.col;
}
)";

// ------------------------------------------------------------
// 3D pipeline: world/view-projection transforms, directional sun +
// hemisphere ambient, distance fog and two-sided lighting.
// ------------------------------------------------------------
const char* kShader3DSource = R"HLSL(
Texture2D g_shadowMap : register(t0);
SamplerComparisonState g_shadowSampler : register(s1);
cbuffer Scene : register(b0) {
    column_major float4x4 uViewProj;
    column_major float4x4 uWorld;
    column_major float4x4 uNormalWorld;
    column_major float4x4 uLightViewProj;
    float4 uLightDir;      // xyz = direction toward the light
    float4 uLightColor;
    float4 uAmbientColor;
    float4 uFogColor;
    float4 uFogParams;     // x = start, y = end, z = amount, w = unused
    float4 uCameraPos;
    float4 uTint;
    float4 uShadowParams;  // x = enabled, y = bias, z = strength, w = map size
    float4 uShadowParams2; // x = normal bias, y = specular, z = shininess, w = emissive
    float4 uReflectionSky;
    float4 uReflectionGround;
    float4 uMaterialParams; // x = reflectivity, y = roughness
    float4 uPointLightPositionRange[4];
    float4 uPointLightColorIntensity[4];
    float4 uPointLightCount;
};
struct VSInput {
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float4 col : COLOR0;
};
struct PSInput {
    float4 pos : SV_POSITION;
    float3 nrm : NORMAL;
    float4 col : COLOR0;
    float3 worldPos : TEXCOORD0;
    float4 shadowPos : TEXCOORD1;
};
PSInput VSMain(VSInput input) {
    PSInput o;
    float4 wp = mul(uWorld, float4(input.pos, 1.0));
    o.worldPos = wp.xyz;
    o.pos = mul(uViewProj, wp);
    o.nrm = mul((float3x3)uNormalWorld, input.nrm);
    o.col = input.col;
    o.shadowPos = mul(uLightViewProj, wp);
    return o;
}
struct VSInstInput {
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float4 col : COLOR0;
    float4 w0 : INSTANCE_WORLD0;
    float4 w1 : INSTANCE_WORLD1;
    float4 w2 : INSTANCE_WORLD2;
    float4 w3 : INSTANCE_WORLD3;
    float4 tint : INSTANCE_TINT;
};
PSInput VSMainInstanced(VSInstInput input) {
    PSInput o;
    // Instance columns are stored like lightfeather::Mat4 (column-major).
    float4 wp = input.w0 * input.pos.x + input.w1 * input.pos.y +
                input.w2 * input.pos.z + input.w3;
    o.worldPos = wp.xyz;
    o.pos = mul(uViewProj, wp);
    o.nrm = input.w0.xyz * input.nrm.x + input.w1.xyz * input.nrm.y +
            input.w2.xyz * input.nrm.z;
    o.col = float4(input.col.rgb * input.tint.rgb, input.col.a * input.tint.a);
    o.shadowPos = mul(uLightViewProj, wp);
    return o;
}
float SampleShadow(float4 shadowPos, float ndl) {
    if (uShadowParams.x < 0.5) return 1.0;
    float3 p = shadowPos.xyz / max(shadowPos.w, 0.0001);
    float2 uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || p.z < 0.0 || p.z > 1.0) return 1.0;
    float bias = uShadowParams.y + (1.0 - saturate(ndl)) * uShadowParams2.x;
    float z = p.z - bias;
    float texel = 1.0 / max(uShadowParams.w, 1.0);
    float sum = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            sum += g_shadowMap.SampleCmpLevelZero(g_shadowSampler, uv + float2(x, y) * texel, z);
        }
    }
    return sum / 9.0;
}
float4 PSMain(PSInput input, bool facing : SV_IsFrontFace) : SV_TARGET {
    float3 n = normalize(input.nrm);
    if (!facing) n = -n;
    float3 l = normalize(uLightDir.xyz);
    float ndl = saturate(dot(n, l));
    float sky = saturate(n.y * 0.5 + 0.5);
    float3 ambient = uAmbientColor.rgb * lerp(0.62, 1.0, sky);
    float shadow = SampleShadow(input.shadowPos, ndl);
    float sun = ndl * lerp(1.0, shadow, saturate(uShadowParams.z));

    float3 viewDir = float3(0.0, 0.0, 1.0);
    if (uShadowParams2.y > 0.0 || uMaterialParams.x > 0.0) {
        viewDir = normalize(uCameraPos.xyz - input.worldPos);
    }
    float spec = 0.0;
    float fresnel = 0.0;
    if (uShadowParams2.y > 0.0) {
        float3 halfDir = normalize(l + viewDir);
        float specPow = max(uShadowParams2.z, 1.0);
        spec = pow(saturate(dot(n, halfDir)), specPow) * uShadowParams2.y;
        spec *= lerp(0.15, 1.0, shadow); // keep a little rim/spec in penumbra
        fresnel = pow(1.0 - saturate(dot(n, viewDir)), 4.0) * uShadowParams2.y * 0.35;
    }

    float3 base = input.col.rgb * uTint.rgb;
    float3 lit = base * (ambient + uLightColor.rgb * sun) + uLightColor.rgb * (spec + fresnel);
    lit += base * uShadowParams2.w; // emissive
    if (uPointLightCount.x > 0.0) {
        [unroll] for (int i = 0; i < 4; ++i) {
            if (i < (int)uPointLightCount.x) {
                float3 toLight = uPointLightPositionRange[i].xyz - input.worldPos;
                float distanceToLight = length(toLight);
                float range = max(uPointLightPositionRange[i].w, 0.001);
                float attenuation = saturate(1.0 - distanceToLight / range);
                attenuation *= attenuation;
                float3 pointDir = toLight / max(distanceToLight, 0.001);
                float pointNdl = saturate(dot(n, pointDir));
                float3 pointColor = uPointLightColorIntensity[i].rgb *
                                    (uPointLightColorIntensity[i].w * attenuation);
                lit += base * pointColor * pointNdl;
                if (uShadowParams2.y > 0.0 && pointNdl > 0.0) {
                    float3 pointHalfDir = normalize(pointDir + viewDir);
                    float pointSpec = pow(saturate(dot(n, pointHalfDir)), max(uShadowParams2.z, 1.0));
                    lit += pointColor * pointSpec * uShadowParams2.y;
                }
            }
        }
    }
    if (uMaterialParams.x > 0.0) {
        float3 reflectedDir = reflect(-viewDir, n);
        float environmentBlend = smoothstep(-0.25, 0.65, reflectedDir.y);
        float3 environment = lerp(uReflectionGround.rgb, uReflectionSky.rgb, environmentBlend);
        float sunPower = lerp(256.0, 8.0, saturate(uMaterialParams.y));
        environment += uLightColor.rgb * pow(saturate(dot(reflectedDir, l)), sunPower);
        float viewFresnel = pow(1.0 - saturate(dot(n, viewDir)), 5.0);
        float reflectance = lerp(0.02, 0.95, saturate(uMaterialParams.x));
        float reflectionWeight = reflectance + (1.0 - reflectance) * viewFresnel;
        lit = lerp(lit, environment, saturate(uMaterialParams.x * reflectionWeight));
    }
    float dist = distance(input.worldPos, uCameraPos.xyz);
    float fog = saturate((dist - uFogParams.x) / max(uFogParams.y - uFogParams.x, 0.001));
    lit = lerp(lit, uFogColor.rgb, fog * uFogParams.z);
    return float4(lit, input.col.a * uTint.a);
}
)HLSL";

// Depth-only shader for the shadow pass (writes depth, no color output).
const char* kShadowShaderSource = R"HLSL(
cbuffer Shadow : register(b0) {
    column_major float4x4 uLightViewProj;
    column_major float4x4 uWorld;
};
struct VSInput {
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float4 col : COLOR0;
};
float4 VSMain(VSInput input) : SV_POSITION {
    float4 wp = mul(uWorld, float4(input.pos, 1.0));
    return mul(uLightViewProj, wp);
}
struct VSInstInput {
    float3 pos : POSITION;
    float4 w0 : INSTANCE_WORLD0;
    float4 w1 : INSTANCE_WORLD1;
    float4 w2 : INSTANCE_WORLD2;
    float4 w3 : INSTANCE_WORLD3;
};
float4 VSMainInstanced(VSInstInput input) : SV_POSITION {
    float4 wp = input.w0 * input.pos.x + input.w1 * input.pos.y +
                input.w2 * input.pos.z + input.w3;
    return mul(uLightViewProj, wp);
}
)HLSL";

// ------------------------------------------------------------
// Post-processing pipeline: fullscreen triangle + bright pass,
// separable Gaussian bloom and final composite (FXAA, bloom,
// ACES tonemap, grading, vignette, grain, chromatic aberration).
// ------------------------------------------------------------
const char* kPostShaderSource = R"HLSL(
Texture2D g_scene : register(t0);
Texture2D g_bloom : register(t1);
Texture2D g_ao : register(t2);
Texture2D g_depth : register(t3);
Texture2D g_history : register(t4);
Texture2DMS<float> g_depthMs : register(t5);
SamplerState g_sampler : register(s0);
cbuffer PostParams : register(b0) {
    float4 p0; // composite: exposure/threshold/bloom/spread; AO: invW/invH/near/far
    float4 p1; // composite: vignette/saturation/contrast/grain; AO: projX/projY/radius/intensity
    float4 p2; // composite: invW/invH/time/chroma; AO: fullTexelX/fullTexelY/bias/unused
    float4 p3; // composite: blurDirX/blurDirY/fxaa/tonemap; AO blur: halfTexelX/halfTexelY
    float4 p4; // composite: x = SSAO composite strength, y = SSAO applied, z = TAA active
    float4 p5; // reserved for future temporal parameters
    column_major float4x4 uInvViewProj;
    column_major float4x4 uPrevViewProj;
};
struct PSInput {
    float4 pos : SV_POSITION;
    float2 uv : TEXCOORD0;
};
PSInput VSMain(uint id : SV_VertexID) {
    PSInput o;
    float2 p = float2((id == 1) ? 3.0 : -1.0, (id == 2) ? 3.0 : -1.0);
    o.pos = float4(p, 0.0, 1.0);
    o.uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}
float3 BloomBright(float2 uv) {
    float3 c = g_scene.Sample(g_sampler, uv).rgb;
    float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
    const float knee = 0.25;
    float soft = clamp(lum - p0.y + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee + 0.0001);
    float contrib = max(soft, lum - p0.y) / max(lum, 0.0001);
    return c * saturate(contrib);
}
float4 PSBright(PSInput input) : SV_TARGET {
    return float4(BloomBright(input.uv), 1.0);
}
float4 PSBlur(PSInput input) : SV_TARGET {
    float2 stepUV = p3.xy;
    float3 c = g_scene.Sample(g_sampler, input.uv).rgb * 0.227027;
    c += (g_scene.Sample(g_sampler, input.uv + stepUV * 1.0).rgb +
          g_scene.Sample(g_sampler, input.uv - stepUV * 1.0).rgb) * 0.1945946;
    c += (g_scene.Sample(g_sampler, input.uv + stepUV * 2.0).rgb +
          g_scene.Sample(g_sampler, input.uv - stepUV * 2.0).rgb) * 0.1216216;
    c += (g_scene.Sample(g_sampler, input.uv + stepUV * 3.0).rgb +
          g_scene.Sample(g_sampler, input.uv - stepUV * 3.0).rgb) * 0.054054;
    c += (g_scene.Sample(g_sampler, input.uv + stepUV * 4.0).rgb +
          g_scene.Sample(g_sampler, input.uv - stepUV * 4.0).rgb) * 0.016216;
    return float4(c, 1.0);
}
float Luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
float3 SampleScene(float2 uv) {
    if (p2.w > 0.0) {
        float2 d = (uv - 0.5) * p2.w;
        return float3(g_scene.Sample(g_sampler, uv + d).r,
                      g_scene.Sample(g_sampler, uv).g,
                      g_scene.Sample(g_sampler, uv - d).b);
    }
    return g_scene.Sample(g_sampler, uv).rgb;
}
float3 ApplyFxaa(float2 uv, float3 rgbM) {
    if (p3.z < 0.5) return rgbM;
    float2 t = p2.xy;
    float3 rgbNW = g_scene.Sample(g_sampler, uv + float2(-t.x, -t.y)).rgb;
    float3 rgbNE = g_scene.Sample(g_sampler, uv + float2( t.x, -t.y)).rgb;
    float3 rgbSW = g_scene.Sample(g_sampler, uv + float2(-t.x,  t.y)).rgb;
    float3 rgbSE = g_scene.Sample(g_sampler, uv + float2( t.x,  t.y)).rgb;
    float lM = Luma(rgbM);
    float lNW = Luma(rgbNW), lNE = Luma(rgbNE), lSW = Luma(rgbSW), lSE = Luma(rgbSE);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
    float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
    if (lMax - lMin < max(0.0312, lMax * 0.125)) return rgbM;
    float2 dir = float2(-((lNW + lNE) - (lSW + lSE)), ((lNW + lSW) - (lNE + lSE)));
    float dirReduce = max((lNW + lNE + lSW + lSE) * 0.03125, 0.0078125);
    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, float2(-8.0, -8.0), float2(8.0, 8.0)) * t;
    float3 rgbA = 0.5 * (g_scene.Sample(g_sampler, uv + dir * (1.0 / 3.0 - 0.5)).rgb +
                         g_scene.Sample(g_sampler, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    float3 rgbB = rgbA * 0.5 + 0.25 * (g_scene.Sample(g_sampler, uv + dir * -0.5).rgb +
                                       g_scene.Sample(g_sampler, uv + dir *  0.5).rgb);
    return (Luma(rgbB) < lMin || Luma(rgbB) > lMax) ? rgbA : rgbB;
}
float3 ACESFilm(float3 x) {
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}
// Screen-space ambient occlusion reconstructs view-space positions from the
// resolved depth buffer. A 12-sample hemisphere rotated per pixel is rendered
// at half resolution, then softened by a 5x5 Gaussian pass.
float LoadDepth(float2 uv) {
    int2 fullSize = max(int2(round(float2(1.0 / max(p2.x, 0.000001),
                                              1.0 / max(p2.y, 0.000001)))), int2(1, 1));
    int2 pixel = clamp(int2(uv * float2(fullSize)), int2(0, 0), fullSize - 1);
    return g_depth.Load(int3(pixel, 0));
}
float3 SsaoViewPos(float2 uv, float depth) {
    float nearZ = p0.z;
    float farZ = p0.w;
    float z = nearZ * farZ / max(farZ - depth * (farZ - nearZ), 0.0001);
    float x = (uv.x * 2.0 - 1.0) * z / max(p1.x, 0.0001);
    float y = (1.0 - uv.y * 2.0) * z / max(p1.y, 0.0001);
    return float3(x, y, z);
}
float4 PSSsao(PSInput input) : SV_TARGET {
    float2 uv = input.uv;
    float depth = LoadDepth(uv);
    if (depth >= 0.99999) return float4(1.0, 1.0, 1.0, 1.0);
    float3 center = SsaoViewPos(uv, depth);
    float2 fullTexel = float2(p2.x, p2.y);
    float rightDepth = LoadDepth(uv + float2(fullTexel.x, 0.0));
    float downDepth = LoadDepth(uv + float2(0.0, fullTexel.y));
    float3 rightPos = SsaoViewPos(uv + float2(fullTexel.x, 0.0), rightDepth);
    float3 downPos = SsaoViewPos(uv + float2(0.0, fullTexel.y), downDepth);
    float3 rawNormal = cross(rightPos - center, downPos - center);
    float normalLengthSq = dot(rawNormal, rawNormal);
    float maxNeighborDelta = max(center.z * 0.05, 0.01);
    if (!(normalLengthSq > 0.00000001) ||
        rightDepth >= 0.99999 || downDepth >= 0.99999 ||
        abs(rightPos.z - center.z) > maxNeighborDelta ||
        abs(downPos.z - center.z) > maxNeighborDelta) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }
    float3 normal = rawNormal * rsqrt(normalLengthSq);

    float angle = frac(52.9829189 * frac(dot(input.pos.xy, float2(0.06711056, 0.00583715)))) * 6.2831853;
    float3 randomVec = float3(cos(angle), sin(angle), 0.0);
    float3 tangent = randomVec - normal * dot(randomVec, normal);
    if (dot(tangent, tangent) < 0.0001) tangent = cross(normal, float3(0.0, 1.0, 0.0));
    tangent = normalize(tangent);
    float3 bitangent = cross(normal, tangent);
    const float3 kernel[12] = {
        float3(0.0588, 0.0588, 0.0588), float3(-0.1823, 0.0882, 0.1425),
        float3(0.3071, -0.1337, 0.1831), float3(-0.0484, -0.3402, 0.1795),
        float3(0.2361, 0.2866, 0.2378), float3(-0.4950, 0.1068, 0.2354),
        float3(0.1963, -0.4872, 0.3101), float3(0.5382, 0.3055, 0.2578),
        float3(-0.3109, 0.5734, 0.4071), float3(0.7309, -0.3085, 0.3037),
        float3(-0.7040, -0.3906, 0.6024), float3(0.4605, 0.7115, 0.5508)
    };
    float occlusion = 0.0;
    float radius = p1.z;
    [unroll] for (int i = 0; i < 12; ++i) {
        float scale = 0.25 + 0.75 * ((float)(i + 1) / 12.0);
        float3 offset = tangent * kernel[i].x + bitangent * kernel[i].y + normal * kernel[i].z;
        float3 samplePos = center + offset * radius * scale;
        float2 sampleUv = float2(samplePos.x * p1.x / samplePos.z * 0.5 + 0.5,
                                 0.5 - samplePos.y * p1.y / samplePos.z * 0.5);
        if (sampleUv.x < 0.0 || sampleUv.x > 1.0 || sampleUv.y < 0.0 || sampleUv.y > 1.0) continue;
        float sampleDepth = LoadDepth(sampleUv);
        float sampleZ = p0.z * p0.w / max(p0.w - sampleDepth * (p0.w - p0.z), 0.0001);
        float range = smoothstep(0.0, 1.0, radius / max(abs(center.z - sampleZ), 0.0001));
        occlusion += (sampleZ < samplePos.z - p2.z ? 1.0 : 0.0) * range;
    }
    float ao = pow(saturate(1.0 - occlusion / 12.0), 1.45);
    return float4(ao, ao, ao, 1.0);
}
// Manual depth resolve for multisampled targets. Read every MSAA sample and
// keep the nearest view depth for SSAO/TAA instead of relying on driver-specific
// depth ResolveSubresource behavior.
float4 PSDepthResolve(PSInput input) : SV_TARGET {
    int2 pixel = int2(max(input.pos.xy, float2(0.0, 0.0)));
    const int count = clamp((int)(p0.x + 0.5), 1, 8);
    float nearest = 1.0;
    [loop] for (int sampleIndex = 0; sampleIndex < 8; ++sampleIndex) {
        if (sampleIndex >= count) break;
        nearest = min(nearest, g_depthMs.Load(pixel, sampleIndex));
    }
    return float4(nearest, 0.0, 0.0, 1.0);
}
float4 PSSsaoBlur(PSInput input) : SV_TARGET {
    float2 texel = p3.xy;
    float sum = 0.0;
    float weightSum = 0.0;
    [unroll] for (int y = -2; y <= 2; ++y) {
        [unroll] for (int x = -2; x <= 2; ++x) {
            float weight = exp(-0.20 * (float)(x * x + y * y));
            sum += g_ao.SampleLevel(g_sampler, input.uv + float2(x, y) * texel, 0).r * weight;
            weightSum += weight;
        }
    }
    float ao = sum / max(weightSum, 0.0001);
    return float4(ao, ao, ao, 1.0);
}
float3 TaaCurrent(float2 uv) {
    float3 c = g_scene.SampleLevel(g_sampler, uv, 0).rgb;
    float ao = lerp(1.0, g_ao.SampleLevel(g_sampler, uv, 0).r, p1.x);
    return c * ao;
}
float4 PSTaa(PSInput input) : SV_TARGET {
    float2 uv = input.uv;
    float2 texel = float2(p2.x, p2.y);
    float3 current = TaaCurrent(uv);
    float alpha = saturate(p0.w);
    if (alpha >= 0.999) return float4(current, 1.0);

    float depth = LoadDepth(uv);
    float4 clip = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    float4 world = mul(uInvViewProj, clip);
    float invW = abs(world.w) > 0.0001 ? 1.0 / world.w : 1.0;
    world *= invW;
    float4 previousClip = mul(uPrevViewProj, float4(world.xyz, 1.0));
    float prevW = abs(previousClip.w) > 0.0001 ? 1.0 / previousClip.w : 1.0;
    float2 prevUv = float2(previousClip.x * prevW * 0.5 + 0.5,
                           0.5 - previousClip.y * prevW * 0.5);
    if (prevUv.x < 0.0 || prevUv.x > 1.0 || prevUv.y < 0.0 || prevUv.y > 1.0) {
        return float4(current, 1.0);
    }

    // Clamp history to the local colour distribution of the new frame. This
    // rejects ghost trails on disoccluded silhouettes and fast-moving ducks
    // while preserving subpixel detail on stable edges.
    float3 lo = current;
    float3 hi = current;
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            if (x == 0 && y == 0) continue;
            float3 n = TaaCurrent(uv + float2((float)x, (float)y) * texel);
            lo = min(lo, n);
            hi = max(hi, n);
        }
    }
    float3 history = g_history.SampleLevel(g_sampler, prevUv, 0).rgb;
    history = clamp(history, lo, hi);
    float feedback = saturate(p1.z);
    float mismatch = saturate(length(history - current) * 3.0);
    alpha = saturate(alpha + mismatch * feedback);
    return float4(max(lerp(history, current, alpha), 0.0), 1.0);
}
float4 PSComposite(PSInput input) : SV_TARGET {
    float3 c = ApplyFxaa(input.uv, SampleScene(input.uv));
    if (p4.y > 0.5) {
        float ao = g_ao.SampleLevel(g_sampler, input.uv, 0).r;
        c *= lerp(1.0, ao, saturate(p4.x));
    }
    c += g_bloom.Sample(g_sampler, input.uv).rgb * p0.z;
    c *= p0.x;
    c = (p3.w > 0.5) ? ACESFilm(c) : saturate(c);
    float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
    c = lerp(float3(lum, lum, lum), c, p1.y);
    c = (c - 0.5) * p1.z + 0.5;
    float2 d = input.uv - 0.5;
    float v = pow(saturate(1.0 - dot(d, d) * p1.x * 2.2), 1.4);
    c *= lerp(1.0, v, 0.85);
    float noise = frac(sin(dot(input.uv * 1024.0 + p2.z, float2(12.9898, 78.233))) * 43758.5453);
    c += (noise - 0.5) * p1.w;
    return float4(saturate(c), 1.0);
}
)HLSL";

constexpr const char* kPostShaderSourceName = "shaders_post";
constexpr const char* kPostBrightEntry = "PSBright";
constexpr const char* kPostBlurEntry = "PSBlur";
constexpr const char* kPostDepthResolveEntry = "PSDepthResolve";
constexpr const char* kPostCompositeEntry = "PSComposite";
constexpr const char* kPostSsaoEntry = "PSSsao";
constexpr const char* kPostSsaoBlurEntry = "PSSsaoBlur";
constexpr const char* kPostTaaEntry = "PSTaa";

// HLSL compilation: diagnostic labels, entry points and shader model targets.
constexpr const char* kShaderSourceName = "shaders";
constexpr const char* kShader3DSourceName = "shaders3d";
constexpr const char* kShadowShaderSourceName = "shaders_shadow";
constexpr const char* kVertexShaderEntry = "VSMain";
constexpr const char* kVertexShaderInstancedEntry = "VSMainInstanced";
constexpr const char* kVertexShaderTarget = "vs_5_0";
constexpr const char* kInstancedWorldSemantic = "INSTANCE_WORLD";
constexpr const char* kInstancedTintSemantic = "INSTANCE_TINT";
constexpr UINT kInstanceSlot = 1;
constexpr UINT kInstanceDataStepRate = 1;
constexpr const char* kPixelShaderEntry = "PSMain";
constexpr const char* kPixelShaderTarget = "ps_5_0";

// Feature levels attempted in order (DX11.0 preferred, DX10.0 fallback).
constexpr D3D_FEATURE_LEVEL kFeatureLevels[] = {
    D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0
};
constexpr D3D_FEATURE_LEVEL kPreferredFeatureLevel = D3D_FEATURE_LEVEL_11_0;

// Swap chain defaults: double buffering, 60 Hz refresh hint, no MSAA.
constexpr UINT kSwapChainBufferCount = 2;
constexpr UINT kDefaultRefreshNumerator = 60;
constexpr UINT kDefaultRefreshDenominator = 1;
constexpr UINT kSampleCountNoMsaa = 1;
constexpr UINT kBackBufferIndex = 0;

// DXGI frame latency limits and the maximum wait for the latency waitable object.
constexpr unsigned kMinFrameLatency = 1;
constexpr unsigned kMaxFrameLatency = 3;
constexpr DWORD kFrameLatencyWaitTimeoutMs = 1000;

// Vertex input layout offsets derived from the vertex structs so they cannot drift.
constexpr UINT kPositionOffset = static_cast<UINT>(offsetof(Vertex, x));
constexpr UINT kTexCoordOffset = static_cast<UINT>(offsetof(Vertex, u));
constexpr UINT kColorOffset = static_cast<UINT>(offsetof(Vertex, r));
constexpr UINT kPosition3DOffset = static_cast<UINT>(offsetof(Vertex3D, x));
constexpr UINT kNormal3DOffset = static_cast<UINT>(offsetof(Vertex3D, nx));
constexpr UINT kColor3DOffset = static_cast<UINT>(offsetof(Vertex3D, r));

// RGBA8 texture defaults: 4 bytes per pixel, one mip level, one array slice.
constexpr UINT kRgba8BytesPerPixel = 4;
constexpr UINT kTextureMipLevels = 1;
constexpr UINT kTextureArraySize = 1;
constexpr int kWhiteTextureSide = 1; // 1x1 fallback texture
constexpr uint8_t kFullWhiteChannel = 255;

// Quad geometry and batched UV input stride (x, y, w, h, u0, v0, u1, v1).
constexpr size_t kVerticesPerQuad = 6; // two triangles per quad
constexpr size_t kFloatsPerTexturedQuad = 8;
constexpr int kSingleQuadCount = 1;

// Pixel -> normalized device coordinates: [0, size] maps to [-1, 1] (Y flipped).
constexpr float kNdcFullRange = 2.0f;
constexpr float kNdcOrigin = 1.0f;
constexpr float kHalf = 0.5f;

// Fixed-function state defaults (all samples/mask bits enabled).
constexpr UINT kFirstResourceSlot = 0;
constexpr UINT kAllSamplesMask = 0xFFFFFFFF;
constexpr float kOpaqueBlendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
constexpr float kMinViewportDepth = 0.0f;
constexpr float kMaxViewportDepth = 1.0f;
constexpr float kDepthClearValue = 1.0f;
constexpr UINT kVSyncPresentInterval = 1;
constexpr UINT kNoVSyncPresentInterval = 0;

// Offsets into the 3D constant buffer as float4 slots.
constexpr int kSceneFloat4Slots = 16 * 4 + 21 * 4;
constexpr int kLightViewProjSlot = 12; // float4 index, 4 slots
constexpr int kLightDirSlot = 16;      // float4 index
constexpr int kLightColorSlot = 17;
constexpr int kAmbientColorSlot = 18;
constexpr int kFogColorSlot = 19;
constexpr int kFogParamsSlot = 20;
constexpr int kCameraPosSlot = 21;
constexpr int kTintSlot = 22;
constexpr int kShadowParamsSlot = 23;
constexpr int kShadowParams2Slot = 24;
constexpr int kReflectionSkySlot = 25;
constexpr int kReflectionGroundSlot = 26;
constexpr int kMaterialParamsSlot = 27;
constexpr int kPointLightPositionSlot = 28;
constexpr int kPointLightColorSlot = 32;
constexpr int kPointLightCountSlot = 36;

// Mirrors the HLSL cbuffer Scene exactly (column-major matrices).
struct SceneConstants {
    float data[kSceneFloat4Slots];
};

struct ShadowConstants {
    float data[16 + 16];
};

// Per-instance data stream for DrawMeshInstanced: column-major world matrix
// (matches Mat4 memory layout) followed by an RGBA tint.
struct MeshInstanceData {
    float world[16];
    float tint[4];
};
constexpr UINT kInstanceDataStride = sizeof(MeshInstanceData);
constexpr UINT kInstanceWorld0Offset = offsetof(MeshInstanceData, world);
constexpr UINT kInstanceWorld1Offset = kInstanceWorld0Offset + sizeof(float) * 4;
constexpr UINT kInstanceWorld2Offset = kInstanceWorld0Offset + sizeof(float) * 8;
constexpr UINT kInstanceWorld3Offset = kInstanceWorld0Offset + sizeof(float) * 12;
constexpr UINT kInstanceTintOffset = offsetof(MeshInstanceData, tint);

// Per-mesh stride / index format for the 3D pipeline.
constexpr UINT kVertex3DStride = sizeof(Vertex3D);
constexpr DXGI_FORMAT kIndexFormat = DXGI_FORMAT_R32_UINT;
constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;

// Shadow map defaults / safety limits.
constexpr int kMinShadowMapSize = 256;
constexpr int kMaxShadowMapSize = 8192;
constexpr INT kShadowDepthBias = 1500;
constexpr float kShadowDepthBiasClamp = 0.0f;
constexpr float kShadowSlopeScaledBias = 2.0f;
constexpr float kShadowBorderColor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

// Post-processing buffer / constant layout.
constexpr int kPostFloat4Slots = 6 * 4;
constexpr int kPostMatrixFloatOffset = kPostFloat4Slots;
constexpr int kPostMatrixFloatSlots = 32;
constexpr int kBloomBufferCount = 2;
constexpr int kBloomDivisor = 2;
constexpr int kMaxBloomPasses = 2;
constexpr int kFullscreenTriangleVertices = 3;
constexpr float kBloomPassSpreadStep = 1.75f;

struct PostConstants {
    float data[kPostFloat4Slots + kPostMatrixFloatSlots];
};

inline void SetPostFloat4(PostConstants& c, int slot, float x, float y, float z, float w) {
    c.data[slot * 4 + 0] = x;
    c.data[slot * 4 + 1] = y;
    c.data[slot * 4 + 2] = z;
    c.data[slot * 4 + 3] = w;
}

inline void SetPostMatrix(PostConstants& c, int floatOffset, const Mat4& matrix) {
    std::memcpy(c.data + floatOffset, matrix.m, sizeof(matrix.m));
}

inline float HaltonSequence(uint32_t index, uint32_t base) {
    float fraction = 1.0f;
    float result = 0.0f;
    while (index > 0) {
        fraction /= static_cast<float>(base);
        result += fraction * static_cast<float>(index % base);
        index /= base;
    }
    return result;
}

// Column-major 4x4 Gauss-Jordan inverse used to reconstruct world positions
// in the temporal reprojection shader.
inline Mat4 InvertMat4(const Mat4& input) {
    double a[4][8] = {};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) a[r][c] = input.m[c * 4 + r];
        a[r][4 + r] = 1.0;
    }
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        for (int r = col + 1; r < 4; ++r) {
            if (std::fabs(a[r][col]) > std::fabs(a[pivot][col])) pivot = r;
        }
        if (std::fabs(a[pivot][col]) < 1e-12) return Mat4{};
        if (pivot != col) {
            for (int c = 0; c < 8; ++c) std::swap(a[col][c], a[pivot][c]);
        }
        const double scale = 1.0 / a[col][col];
        for (int c = 0; c < 8; ++c) a[col][c] *= scale;
        for (int r = 0; r < 4; ++r) {
            if (r == col) continue;
            const double factor = a[r][col];
            for (int c = 0; c < 8; ++c) a[r][c] -= factor * a[col][c];
        }
    }
    Mat4 out;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) out.m[c * 4 + r] = static_cast<float>(a[r][4 + c]);
    }
    return out;
}
}
}

