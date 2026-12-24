#pragma once
// Screen looks: the ReShade presets that come with Project Reformed, done again as passes over the finished frame.
//
// ReShade itself and its effects are Direct3D programs for the PC game. These are their formulas, written anew: the
// presets' own settings, their effects in their order. By (as the effects' files say): AdaptiveTonemapper, NeoBloom,
// ArcaneBloom by luluco250; MagicBloom by luluco250 after Kermles; AmbientLight by Ganossa (GEM); Prism by Daodan and Jakob
// Maximilian Fober; Technicolor2 by Prod80 and CeeJay; Colourfulness by bacondither; qUINT Lightroom by Pascal Gilcher; MultiLUT
// by Otis and Marty McFly; Clarity by Ioxa; Reflective Bump Mapping by Marty McFly; BIAA, Depth Cues and Smart Sharp by
// Jose Negrete (BlueSkyDefender); CAS by AMD, for ReShade by SLSNe and Marty McFly.
// Not in: RTGI (ray traced light, six of the seven presets have it): it isn't free to copy, and far too heavy here.
//
// The shaders are in the part of MSL that HLSL has too, with names for the rest (Msl): out/mods/fx/run.cpp compares them with
// the originals in Direct3D. A shader gets `uv` (0 to 1) and gives `o`. Its textures are t0, t1, ... in the order of the pass's `in`.
//
// Sizes: ReShade's effects count in pixels of the screen, and on the PC that is likely 1080 lines. Blurs and shifts here are counted
// in such pixels (REF) whatever size is drawn, so a look doesn't grow at a lower resolution. Only what sharpens or
// smooths edges goes by the drawn pixels (PX).
#include <cstdint>
#include <string>
#include <vector>

namespace ps::looks {

enum class Format { kRgba8, kR8, kRgba16F, kR16F, kR32F };

struct Texture {
  const char* name;
  Format format;
  float div;         // its size: the picture at 1080 lines divided by this; below 0: the drawn frame's size by -div; 0: w x h
  uint16_t w, h;
  uint8_t mips = 1;
  bool kept = false;  // from one frame to the next: a pass that writes it reads the last one's
};

// Inputs and outputs are names of textures, or "frame" (the picture so far; a pass that writes it gives the next), "depth" (0 far, 1
// near, 1x1 and 0 without a 3D view), "lut" (Look::lut). With ":s" its colours are read, or written, as linear light.
struct Pass {
  const char* shader;
  const char* out;
  const char* in;
  float p[4] = {0, 0, 0, 0};
  bool once = false;  // only for the first frame: it doesn't change
};

struct Look {
  std::string name;
  std::vector<Texture> textures;
  std::vector<Pass> passes;
  bool lut = false;  // needs looks.lut: MultiLUT's row of 32 pictures of 32x32
};

struct Shader {
  const char* name;
  int textures;
  const char* code;
};

// k0: PX.xy, REF.xy; k1: seconds since the last frame, AmbientLight's slow wave, width by height, 1 for the first frame; p: the pass's.
struct Args {
  float k0[4], k1[4], p[4];
};

inline const char* kCommon = R"(
FN float luma709(float3 c) { return dot(c, float3(0.2126f, 0.7152f, 0.0722f)); }
FN float max3(float3 c) { return max(c.x, max(c.y, c.z)); }
FN float min3(float3 c) { return min(c.x, min(c.y, c.z)); }
FN float3 overOne(float3 c) { return c / (F3(1.0f) + c); }
FN float3 filmicPart(float3 c) {
  return ((c * (0.15f * c + F3(0.05f)) + F3(0.004f)) / (c * (0.15f * c + F3(0.5f)) + F3(0.06f))) - F3(0.02f / 0.3f);
}
FN float3 filmic(float3 c, float exposure) { return filmicPart(c * exposure) / filmicPart(F3(11.2f)); }
FN float3 aces(float3 c) {
  float3 v = float3(dot(c, float3(0.59719f, 0.35458f, 0.04823f)), dot(c, float3(0.076f, 0.90834f, 0.01566f)),
                    dot(c, float3(0.0284f, 0.13383f, 0.83777f)));
  v = (v * (v + F3(0.0245786f)) - F3(0.000090537f)) / (v * (0.983729f * v + F3(0.432951f)) + F3(0.238081f));
  return saturate(float3(dot(v, float3(1.60475f, -0.53108f, -0.07367f)), dot(v, float3(-0.10208f, 1.10813f, -0.00605f)),
                         dot(v, float3(-0.00327f, -0.07276f, 1.07602f))));
}
// ReShade's own depth: 0 near, 1 at 1000. The game's depth is 0 far, 1 near.
FN float farness(float z) { float d = 1.0f - z; return d / (1000.0f - d * 999.0f); }
FN float farness2(float z, float nearest) { float d = 1.0f - z; return saturate(nearest / (1.0f + d * (nearest - 1.0f))); }
FN float3 hueChromaValue(float3 c) {
  float4 a = c.y < c.z ? float4(c.z, c.y, -1.0f, 2.0f / 3.0f) : float4(c.y, c.z, 0.0f, -1.0f / 3.0f);
  float4 b = c.x < a.x ? float4(a.x, a.y, a.w, c.x) : float4(c.x, a.y, a.z, a.x);
  float d = b.x - min(b.w, b.y);
  return float3(abs((b.w - b.y) / (6.0f * d + 1e-10f) + b.z), d, b.x);
}
FN float3 toHsl(float3 c) {
  float3 h = hueChromaValue(saturate(c));
  float l = h.z - h.y * 0.5f;
  return float3(h.x, h.y / (1.0000001f - abs(l * 2.0f - 1.0f)), l);
}
FN float3 fromHsl(float3 h) {
  h = saturate(h);
  float3 c = saturate(float3(abs(h.x * 6.0f - 3.0f) - 1.0f, 2.0f - abs(h.x * 6.0f - 2.0f), 2.0f - abs(h.x * 6.0f - 4.0f)));
  return (c - F3(0.5f)) * ((1.0f - abs(2.0f * h.z - 1.0f)) * h.y) + F3(h.z);
}
FN float bump(float x, float middle, float width) { return saturate(1.0f - abs((x - middle) / width)); }
)";

inline const Shader kShaders[] = {
    // ---- shared
    {"average", 1, "o = F4(dot(TEX(0, uv).xyz, P.xyz));"},
    // The eye gets used to it. t0: brightness with mips, t1: as it was. P: seconds it takes (0: P.z of the way a frame, at 60), mip.
    {"adapt", 2, R"(
  float now = clamp(TEXL(0, F2(0.5f), P.y).x, 0.0f, 1.0e4f), was = TEXN(1, F2(0.5f)).x;
  float t = P.x > 0.0f ? saturate(DT / P.x) : 1.0f - pow(1.0f - P.z, DT * 60.0f);
  o = F4(FIRST > 0.5f ? now : mix(was, now, t));)"},
    // ---- AdaptiveTonemapper (ACES). P: amount, exposure
    {"tonemap", 2, R"(
  float4 c = TEX(0, uv);
  float e = P.y / clamp(TEXN(1, F2(0.5f)).x, 1.0e-5f, 1.0f);
  o = float4(mix(c.xyz, aces(c.xyz * e) / aces(F3(e)).x, F3(P.x)), 1.0f);)"},
    // ---- MagicBloom. Its blur is 9x9: here across, then down. P: step, then (the first one, downwards) intensity
    {"magic_blur", 1, R"(
  const float w[5] = {0.199471f, 0.176033f, 0.120985f, 0.0647588f, 0.0269955f};
  float3 c = TEX(0, uv).xyz * w[0];
  for (int i = 1; i < 5; i++) c += (TEX(0, uv + P.xy * float(i)).xyz + TEX(0, uv - P.xy * float(i)).xyz) * w[i];
  if (P.y > 0.0f) c *= 1.02352f;
  if (P.z > 0.0f) c = c * c * P.z;
  o = float4(c, 1.0f);)"},
    {"magic_blend", 10, R"(
  float3 b = (TEX(1, uv).xyz + TEX(2, uv).xyz + TEX(3, uv).xyz + TEX(4, uv).xyz + TEX(5, uv).xyz + TEX(6, uv).xyz +
              TEX(7, uv).xyz + TEX(8, uv).xyz) * 0.125f;
  b = filmic(b, P.x / max(TEXN(9, F2(0.5f)).x, 0.00001f));
  if (FIRST > 0.5f) b = F3(0.0f);  // (its eye has seen nothing yet: the original starts with a white flash)
  o = float4(F3(1.0f) - (F3(1.0f) - TEX(0, uv).xyz) * (F3(1.0f) - b), 1.0f);)"},
    // ---- AmbientLight
    {"ambient_high", 1, R"(
  float3 x = TEX(0, uv).xyz;
  float m = max3(x);
  x *= m * m;
  float base = (x.x + x.y + x.z) / 3.0f;
  float r = x.x * 2.0f - base, g = x.y * 2.0f - base, b = x.z * 2.0f - base;
  if (r < 0.0f) { g += r / 2.0f; b += r / 2.0f; r = 0.0f; }
  if (g < 0.0f) { b += g / 2.0f; r = r > -g / 2.0f ? r + g / 2.0f : 0.0f; g = 0.0f; }
  if (b < 0.0f) { r = r > -b / 2.0f ? r + b / 2.0f : 0.0f; g = g > -b / 2.0f ? g + b / 2.0f : 0.0f; b = 0.0f; }
  if (r > 1.0f) { g += (r - 1.0f) / 2.0f; b += (r - 1.0f) / 2.0f; r = 1.0f; }
  if (g > 1.0f) { b += (g - 1.0f) / 2.0f; r = r + (g - 1.0f) < 1.0f ? r + (g - 1.0f) / 2.0f : 1.0f; g = 1.0f; }
  if (b > 1.0f) {
    r = r + (b - 1.0f) < 1.0f ? r + (b - 1.0f) / 2.0f : 1.0f;
    g = g + (b - 1.0f) < 1.0f ? g + (b - 1.0f) / 2.0f : 1.0f;
    b = 1.0f;
  }
  o = float4(r, g, b, 1.0f);)"},
    // (its middle sample is always under the presets' thresholds, 21 and 34, so it has none). P.xy: a texel, one way
    {"ambient_blur", 1, R"(
  const float at[4] = {2.4347826f, 4.347826f, 6.2608695f, 8.173913f};
  const float w[4] = {0.27276957f, 0.111690125f, 0.024067905f, 0.0021112196f};
  float3 c = F3(0.0f);
  for (int i = 0; i < 4; i++) {
    float2 a = uv + P.xy * at[i], b = uv - P.xy * at[i];
    if (max(a.x, a.y) < 1.05f) c += TEX(0, a).xyz * w[i];
    if (min(b.x, b.y) > -0.05f) c += TEX(0, b).xyz * w[i];
  }
  o = float4(c * (1.08f + WAVE * 0.0002f), 1.0f);)"},
    {"ambient_blend", 2, R"(
  float3 c = TEX(0, uv).xyz, high = min(F3(0.0325f), TEX(1, uv).xyz) * 1.15f;
  float dither = 0.15f / 1023.0f;
  dither *= 2.0f - 4.0f * fract(dot(uv, float2(1.0f / 16.0f, 10.0f / 36.0f) / PX) + 0.25f);
  float3 full = F3(1.0f) - (F3(1.0f) - c) * (F3(1.0f) - high) + F3(dither);
  float3 lit = mix(c, full, F3(P.x));
  float sum = lit.x + lit.y + lit.z;
  if (sum <= 0.008f) lit = mix(c, full, F3(P.x * 0.85f * sum));
  o = float4(min3(c) >= 1.0f ? F3(1.0f) : lit, 1.0f);)"},
    // ---- Prism (colours part towards the edges). P: aberration, curve, samples
    {"prism", 1, R"(
  float2 away = uv - F2(0.5f);
  away.x *= ASPECT;
  float shift = pow(2.0f * length(away) / sqrt(ASPECT * ASPECT + 1.0f), P.y) * P.x * REF.y * 2.0f;
  float3 c = F3(0.0f);
  if (abs(shift) < REF.y) {
    c = TEX(0, uv).xyz;
  } else {
    int n = int(P.z);
    for (int i = 0; i < n; i++) {
      float at = float(i) / P.z, h = at * 4.0f;
      float2 q = away / (shift * (at - 0.5f) + 1.0f);
      q.x /= ASPECT;
      float3 tint = saturate(F3(1.5f) - abs(F3(h) - float3(1.0f, 2.0f, 1.0f)));
      float end = saturate(h - 3.5f);
      tint.x += end;
      tint.z = 1.0f - (tint.z + end);
      c += tint * TEXM(0, q + F2(0.5f)).xyz;
    }
    c *= 2.0f / P.z;
  }
  o = float4(c, 1.0f);)"},
    // ---- Colourfulness. P: how much
    {"colourful", 1, R"(
  float3 c = saturate(TEX(0, uv).xyz);
  float l = sqrt(dot(c * c, float3(0.2558f, 0.6511f, 0.0931f)));
  float3 d = c - F3(l), more = d * P.x;
  if (P.x > 0.0f) {
    float up = (1.0002f - l) / (abs(max3(d)) + 0.0001f), down = (l + 0.0002f) / (abs(min3(d)) + 0.0001f);
    float3 most = max(abs(d * (min(min(up, down), 32.0f) - 1.0f)), F3(1e-7f));
    more = more * most / sqrt(most * most + more * more);
  }
  o = float4(saturate(c + more), 1.0f);)"},
    // ---- the cinematic one: Technicolor2, ArcaneBloom, Lightroom
    {"technicolor", 1, R"(
  float3 c = saturate(TEX(0, uv).xyz), n = F3(1.0f) - c;
  float3 a = c * n.yxy * n.zzx, b = a * float3(0.458824f, 0.490196f, 0.254902f);
  float3 t = c - b.yxy + a * 1.5f - b.zzx;
  c = mix(c, t, F3(0.506f));
  o = float4(mix(F3(dot(c, F3(0.333f))), c, F3(0.585f)), 1.0f);)"},
    {"arcane_light", 1, R"(
  float3 c = TEX(0, uv).xyz;
  c = mix(c, c * c * c, F3(0.087f));
  float m = max3(c);
  o = float4(c * (m / max(1.0f - m, 0.01f)), 1.0f);)"},
    {"arcane_box", 1, R"(
  o = 0.25f * (TEX(0, uv - P.xy * 0.5f) + TEX(0, uv + P.xy * 0.5f) + TEX(0, uv + float2(-P.x, P.y) * 0.5f) +
               TEX(0, uv + float2(P.x, -P.y) * 0.5f));)"},
    {"arcane_blur", 1, R"(
  const float w[7] = {0.132981f, 0.125794f, 0.106483f, 0.080657f, 0.05467f, 0.033159f, 0.017997f};
  float3 c = TEX(0, uv).xyz * w[0];
  for (int i = 1; i < 7; i++) c += (TEX(0, uv + P.xy * float(i)).xyz + TEX(0, uv - P.xy * float(i)).xyz) * w[i];
  o = float4(c, 1.0f);)"},
    {"arcane_blend", 7, R"(
  float3 c = TEX(0, uv).xyz;
  c = c / max(F3(1.0f) - c, F3(0.01f));
  c += (TEX(1, uv).xyz + TEX(2, uv).xyz * (6.0f / 9.0f) + TEX(3, uv).xyz * (3.0f / 9.0f) + TEX(4, uv).xyz * (2.0f / 9.0f) +
        TEX(5, uv).xyz * (6.0f / 9.0f)) * 0.0011f;
  c *= mix(1.0f, 1.0f / max(TEXN(6, F2(0.5f)).x, 0.001f), 0.04f);
  o = float4(overOne(c), 1.0f);)"},
    {"lightroom_table", 0, R"(
  float2 at = uv * float2(4096.0f, 64.0f);
  float3 c = float3((fract(at.x / 64.0f) - 0.5f / 64.0f) / (1.0f - 1.0f / 64.0f),
                    (fract(at.y / 64.0f) - 0.5f / 64.0f) / (1.0f - 1.0f / 64.0f), floor(at.x / 64.0f) / 63.0f);
  c = saturate((c * 255.0f - F3(10.0f)) / 255.0f);
  float3 dark = F3(1.0f) - smoothstep(F3(0.0f), F3(0.25f), c);
  c = pow(max(c, F3(0.0f)), exp2(dark * (exp2(0.094f) - 1.0f)));
  c = saturate(mix(c, c * c * (F3(3.0f) - 2.0f * c), F3(0.71f)));
  float3 h = toHsl(c);
  h.y = pow(saturate(h.y * 0.6f), exp2(-0.3f));
  h = saturate(h);
  float part[7], sat[7], light[7], hue[7];
  part[0] = max(bump(h.x, 0.0f, 1.0f / 12.0f), bump(h.x, 1.0f, 1.0f / 6.0f));
  part[1] = bump(h.x, 1.0f / 12.0f, 1.0f / 12.0f);
  part[2] = h.x <= 2.0f / 12.0f ? bump(h.x, 2.0f / 12.0f, 1.0f / 12.0f) : bump(h.x, 2.0f / 12.0f, 1.0f / 6.0f);
  part[3] = bump(h.x, 4.0f / 12.0f, 1.0f / 6.0f);
  part[4] = bump(h.x, 6.0f / 12.0f, 1.0f / 6.0f);
  part[5] = bump(h.x, 8.0f / 12.0f, 1.0f / 6.0f);
  part[6] = bump(h.x, 10.0f / 12.0f, 1.0f / 6.0f);
  sat[0] = 0.219f; sat[1] = 0.304f; sat[2] = 0.141f; sat[3] = 0.068f; sat[4] = -0.2f; sat[5] = 0.4f; sat[6] = 0.3f;
  light[0] = 0.0f; light[1] = 0.0f; light[2] = 0.0f; light[3] = 0.0f; light[4] = -0.2f; light[5] = 0.4f; light[6] = 0.0f;
  hue[0] = 1.0f; hue[1] = 1.0f / 12.0f; hue[2] = 2.0f / 12.0f; hue[3] = 4.0f / 12.0f; hue[4] = 6.0f / 12.0f;
  hue[5] = 8.0f / 12.0f; hue[6] = 10.0f / 12.0f;
  c = F3(0.0f);
  for (int i = 0; i < 7; i++)
    c += part[i] * fromHsl(float3(hue[i], saturate(h.y + h.y * sat[i]),
                                  h.z * exp2(sqrt(h.y) * light[i] * (1.0f - h.z) * h.y)));
  o = float4(c, 1.0f);)"},
    {"lightroom", 2, R"(
  float3 q = TEX(0, uv).xyz * 63.0f;
  float2 at = (q.xy + F2(0.5f)) / float2(4096.0f, 64.0f);
  at.x += floor(q.z) / 64.0f;
  o = float4(mix(TEX(1, at).xyz, TEX(1, at + float2(1.0f / 64.0f, 0.0f)).xyz, F3(fract(q.z))), 1.0f);)"},
    // ---- NeoBloom and MultiLUT
    // (made at half of its 1024x1024, whose first level nothing reads: four samples a pixel)
    {"neo_down", 2, R"(
  float3 sum = F3(0.0f);
  for (int i = 0; i < 4; i++) {
    float2 at = uv + float2((i & 1) != 0 ? 1.0f : -1.0f, (i & 2) != 0 ? 1.0f : -1.0f) * (0.5f / 1024.0f);
    float3 c = TEX(0, at).xyz;
    c = saturate(mix(F3(luma709(c)), c, F3(2.552f)));
    float m = max3(c);
    c *= m / max(1.0f - m, 0.01f);
    float d = farness(TEXD(1, at).x);
    float near = smoothstep(d - 0.672f, d + 0.672f, 0.423f), far = smoothstep(0.31f, 1.654f, d);
    c *= mix(1.0f, 10.0f, near) * mix(1.0f, 5.58f, (1.0f - near) * (1.0f - far)) * mix(1.0f, 0.91f, far);
    sum += c;
  }
  o = float4(sum * 0.25f, 1.0f);)"},
    {"neo_split", 1, R"(
  const float4 r[5] = {float4(0.0f, 0.5f, 0.5f, 0.0f), float4(0.5f, 0.0f, 0.25f, 1.0f), float4(0.75f, 0.875f, 0.125f, 2.0f),
                       float4(0.875f, 0.0f, 0.0625f, 4.0f), float4(0.0f, 0.0f, 0.03f, 6.0f)};
  float3 c = F3(0.0f);
  for (int i = 0; i < 5; i++) {
    float2 q = (uv - r[i].xy) / r[i].z;
    if (min(q.x, q.y) >= 0.0f && max(q.x, q.y) <= 1.0f)
      c += TEXL(0, (q - F2(0.5f)) * (1.0f + 0.466f * float(i + 1)) + F2(0.5f), r[i].w).xyz;
  }
  o = float4(c, 1.0f);)"},
    {"neo_blur", 1, R"(
  float3 c = F3(0.0f);
  float all = 0.0f;
  for (int i = -5; i <= 6; i++) {
    float w = exp(-float(i * i) / (2.0f * 1.55f * 1.55f));
    c += TEX(0, uv + P.xy * float(i)).xyz * w;
    all += w;
  }
  o = float4(c / all, 1.0f);)"},
    {"neo_join", 1, R"(
  const float3 r[5] = {float3(0.0f, 0.5f, 0.5f), float3(0.5f, 0.0f, 0.25f), float3(0.75f, 0.875f, 0.125f),
                       float3(0.875f, 0.0f, 0.0625f), float3(0.0f, 0.0f, 0.03f)};
  float3 c = F3(0.0f);
  float all = 0.0f;
  for (int i = 0; i < 5; i++) {
    float2 q = (uv - F2(0.5f)) / (1.0f + 0.466f * float(i + 1)) + F2(0.5f);
    float d = float(i) - 2.437f, w = exp(-d * d / (2.0f * 2.915f * 2.915f));
    c += TEX(0, q * r[i].z + r[i].xy).xyz * w;
    all += w;
  }
  o = float4(c / all, 1.0f);)"},
    {"neo_blend", 2, R"(
  float3 c = TEX(0, uv).xyz;
  o = float4(overOne(c / max(F3(1.0f) - c, F3(0.01f)) + TEX(1, uv).xyz * 0.0001f), 1.0f);)"},
    // P: chroma, luma
    {"multilut", 2, R"(
  float3 c = TEX(0, uv).xyz;
  float2 at = (c.xy * 31.0f + F2(0.5f)) / float2(1024.0f, 32.0f);
  float b = c.z * 31.0f, part = fract(b);
  at.x += (b - part) / 32.0f;
  float3 l = mix(TEX(1, at).xyz, TEX(1, at + float2(1.0f / 32.0f, 0.0f)).xyz, F3(part));
  float a = length(c), n = length(l);
  o = float4(mix(c / max(a, 1e-5f), l / max(n, 1e-5f), F3(P.x)) * mix(a, n, P.y), 1.0f);)"},
    // ---- the wet one: Reflective Bump Mapping, Clarity
    {"wet", 2, R"(
#define FARNESS(q) farness(TEXD(1, q).x)
#define PLACE(q) (float3((q) * 2.0f - F2(1.0f), 1.0f) * (FARNESS(q) * 1000.0f))
#define GREY(q) dot(TEX(0, q).xyz, float3(0.299f, 0.587f, 0.114f))
  float2 dx = float2(REF.x, 0.0f), dy = float2(0.0f, REF.y);
  float d = max(FARNESS(uv), 1e-6f);
  float3 at = PLACE(uv), x1 = PLACE(uv + dx) - at, x2 = at - PLACE(uv - dx), y1 = PLACE(uv + dy) - at, y2 = at - PLACE(uv - dy);
  if (abs(x1.z) > abs(x2.z)) x1 = x2;
  if (abs(y1.z) > abs(y2.z)) y1 = y2;
  float3 face = normalize(cross(y1, x1));
  float2 gap = 0.01f * REF / d, sx = float2(gap.x, 0.0f), sy = float2(0.0f, gap.y);
  float scale = 0.0002f / d + 0.1f;
  float2 keep = max(F2(0.0f), F2(1.0f) - 1000.0f * float2(abs(FARNESS(uv - sx) - FARNESS(uv + sx)), abs(FARNESS(uv - sy) - FARNESS(uv + sy))));
  float3 rough = normalize(float3((GREY(uv - sx) - GREY(uv + sx)) * scale / (2.0f * gap.x) * keep.x,
                                  (GREY(uv - sy) - GREY(uv + sy)) * scale / (2.0f * gap.y) * keep.y, 1.0f));
  float3 n = normalize(float3(face.xy * rough.z + rough.xy * face.z, face.z * rough.z));
  n = normalize(mix(face, n, F3(2.0f)));
  float3 c = TEX(0, uv).xyz, sum = F3(0.0f);
  for (int i = 1; i <= 32; i++) {
    float2 q = uv + n.xy * REF * (float(i) * (100.0f / 32.0f));
    float3 s = TEX(0, q).xyz;
    float w = (1.0f - smoothstep(0.0f, 0.005f, d - FARNESS(q))) * smoothstep(0.3f, 0.50001f, dot(s, float3(0.299f, 0.587f, 0.114f)));
    sum += mix(c, s, F3(w));
  }
  sum /= 32.0f;
  float side = 1.0f - dot(-normalize(at), n);
  float shine = saturate(mix(side * side * side * side * side, 1.0f, 0.3f)) * 0.5f;
  float3 h = hueChromaValue(c);
  float mask = 0.5f * bump(h.x, 0.0f, 1.0f / 12.0f) + 0.6f * bump(h.x, 1.0f / 12.0f, 1.0f / 12.0f) +
               0.6f * bump(h.x, 1.0f / 6.0f, 1.0f / 6.0f) + 0.5f * bump(h.x, 1.0f, 1.0f / 6.0f);
  mask = mix(1.0f, mask, smoothstep(0.0f, 0.2f, h.y / (h.z + 1e-10f)) * smoothstep(0.0f, 0.1f, h.z));
  o = float4(mix(c, sum, F3(shine * mask)), 1.0f);)"},
    // P: step; the weights of t0's red, green and blue are its luma, or red alone (P.z)
    {"clarity_blur", 1, R"(
  const float at[3] = {1.1824255f, 3.0293122f, 5.00407f};
  const float w[3] = {0.29596f, 0.00456565f, 0.00000149f};
  float4 c = TEX(0, uv) * 0.39894f;
  for (int i = 0; i < 3; i++) c += (TEX(0, uv + P.xy * at[i]) + TEX(0, uv - P.xy * at[i])) * w[i];
  o = F4(P.z > 0.0f ? c.x : dot(c.xyz, float3(0.32786885f, 0.655737705f, 0.0163934436f)));)"},
    {"clarity", 2, R"(
  const float at[3] = {1.1824255f, 3.0293122f, 5.00407f};
  const float w[3] = {0.29596f, 0.00456565f, 0.00000149f};
  float soft = TEX(1, uv).x * 0.39894f;
  for (int i = 0; i < 3; i++) soft += (TEX(1, uv + P.xy * at[i]).x + TEX(1, uv - P.xy * at[i]).x) * w[i];
  float3 c = TEX(0, uv).xyz;
  float l = dot(c, float3(0.32786885f, 0.655737705f, 0.0163934436f));
  float s = (l + 1.0f - soft) * 0.5f;
  s = mix(s, smoothstep(0.0f, 1.0f, s), s >= 0.5f ? 0.562f : 0.386f);
  s = l + 2.0f * s - 1.0f;
  const float dark = 108.0f / 255.0f + 0.0001f, bright = 171.0f / 255.0f - 0.0001f;
  float mean = dot(c, F3(0.333333f));
  s = mix(l, s, smoothstep(dark * 0.8f, dark * 1.2f, mean) * (1.0f - smoothstep(bright * 0.8f, bright * 1.2f, mean)));
  o = float4(saturate(c / max(l, 1e-5f) * mix(l, s, 0.478f)), 1.0f);)"},
    // ---- UCVE: BIAA, Depth Cues, Smart Sharp, CAS
    // (its 3x3 edge detections with four samples each, added up)
    {"biaa", 1, R"(
#define GREY(x, y) dot(TEX(0, uv + float2(x, y) * PX).xyz, F3(0.333f))
  float3 c = TEX(0, uv).xyz;
  float2 e = float2(GREY(0.0f, 1.0f) - GREY(0.0f, -1.0f), GREY(1.0f, 0.0f) - GREY(-1.0f, 0.0f));
  if (length(e) >= 0.3267202f) {
    e = F2(0.0f);
    for (int i = -1; i <= 1; i++)
      e += 2.0f * float2(GREY(float(i), 1.5f) - GREY(float(i), -1.5f), GREY(1.5f, float(i)) - GREY(-1.5f, float(i)));
    float2 n = float2(e.x, -e.y) * PX;
    c = c * 0.334f + 0.111f * (TEX(0, uv + n * 0.5f).xyz + TEX(0, uv - n * 0.5f).xyz + TEX(0, uv + n * 0.25f).xyz +
                               TEX(0, uv - n * 0.25f).xyz + TEX(0, uv + n).xyz + TEX(0, uv - n).xyz);
  }
  o = float4(c, 1.0f);)"},
    {"cues_blur", 1, R"(
  float sum = 2.0f * luma709(TEX(0, uv).xyz);
  for (int i = 1; i <= 10; i++) {
    float2 a = float2(2.775f * REF.x * float(i), 0.0f);
    sum += luma709(TEX(0, uv + a).xyz) + luma709(TEX(0, uv - a).xyz);
  }
  o = F4(sum / 22.0f);)"},
    {"cues", 2, R"(
  float2 s = 16.65f * REF, h = s * 0.5f;
  float m = TEX(1, uv).x + TEX(1, uv + float2(s.x, 0.0f)).x + TEX(1, uv - float2(s.x, 0.0f)).x + TEX(1, uv + float2(0.0f, s.y)).x +
            TEX(1, uv - float2(0.0f, s.y)).x + TEX(1, uv + float2(h.x, 0.0f)).x + TEX(1, uv - float2(h.x, 0.0f)).x +
            TEX(1, uv + float2(0.0f, h.y)).x + TEX(1, uv - float2(0.0f, h.y)).x;
  o = F4(saturate(mix(1.0f, luma709(TEX(0, uv).xyz) * 9.0f / max(m, 1e-4f), 0.666f)));)"},
    {"cues_blend", 3, R"(
  o = float4(TEX(0, uv).xyz * mix(TEXL(1, uv, 0.82f).x, 1.0f, farness2(TEXN(2, uv).x, 0.125f / 417.5f)), 1.0f);)"},
    {"smart_sharp", 2, R"(
#define GREY(x, y) luma709(TEX(0, uv + float2(x, y) * PX).xyz)
  float3 c = TEX(0, uv).xyz, sum = F3(0.0f);
  float up = GREY(0.0f, -1.0f), left = GREY(-1.0f, 0.0f), mid = luma709(c), right = GREY(1.0f, 0.0f), down = GREY(0.0f, 1.0f);
  float lo = min(min(min(left, mid), min(right, up)), down), hi = max(max(max(left, mid), max(right, up)), down);
  float mask = saturate(min(lo, 2.0f - hi) / max(hi, 1e-6f)), all = 0.0f;
  for (int i = -2; i <= 2; i++)
    for (int j = -2; j <= 2; j++) {
      float3 s = TEX(0, uv + float2(float(i), float(j)) * 0.625f * PX).xyz, d = s - c;
      float w = exp(-8.0f * dot(d, d));
      all += w;
      sum += s * w;
    }
  float3 soft = saturate(sum / all);
  float near = 1.0f - farness2(TEXN(1, uv).x, 0.125f / 1000.0f);
  o = float4(c + (c - soft) * (0.62f * 3.1f * mask * 0.62f * near), 1.0f);)"},
    {"cas", 1, R"(
#define AT(x, y) TEX(0, uv + float2(x, y) * PX).xyz
  float3 a = AT(-1.0f, -1.0f), b = AT(0.0f, -1.0f), c = AT(1.0f, -1.0f), d = AT(-1.0f, 0.0f), e = AT(0.0f, 0.0f), f = AT(1.0f, 0.0f);
  float3 g = AT(-1.0f, 1.0f), h = AT(0.0f, 1.0f), i = AT(1.0f, 1.0f);
  float3 lo = min(min(min(d, e), min(f, b)), h), hi = max(max(max(d, e), max(f, b)), h);
  lo += min(lo, min(min(a, c), min(g, i)));
  hi += max(hi, max(max(a, c), max(g, i)));
  float3 w = sqrt(saturate(min(lo, F3(2.0f) - hi) / max(hi, F3(1e-6f)))) * -0.125f;
  o = float4(mix(e, saturate(((b + d + f + h) * w + e) / (4.0f * w + F3(1.0f))), F3(0.9f)), 1.0f);)"},
};

// ---- the presets

// The ids are the setting's values (Shared.mm) and host_main.cpp's; 0: none.
inline std::vector<Look> MakeLooks() {
  std::vector<Look> all;
  using F = Format;
  auto tonemap = [](Look& l, float amount, float exposure) {
    l.textures.push_back({"tm_light", F::kR16F, 0, 256, 256, 9});
    l.textures.push_back({"tm_eye", F::kR32F, 0, 1, 1, 1, true});
    l.passes.push_back({"average", "tm_light", "frame:s", {0.299f, 0.587f, 0.114f, 0}});
    l.passes.push_back({"adapt", "tm_eye", "tm_light tm_eye", {1, 8, 0, 0}});
    l.passes.push_back({"tonemap", "frame:s", "frame:s tm_eye", {amount, exposure, 0, 0}});
  };
  auto magic = [](Look& l, float intensity) {
    static const char *kAcross[8] = {"m1x", "m2x", "m3x", "m4x", "m5x", "m6x", "m7x", "m8x"},
                      *kDone[8] = {"m1", "m2", "m3", "m4", "m5", "m6", "m7", "m8"};
    static const float kStep[8] = {2, 4, 8, 8, 16, 32, 64, 128};
    for (int i = 0; i < 8; i++) {
      const float div = float(2 << i);
      l.textures.push_back({kAcross[i], F::kRgba16F, div, 0, uint16_t(i ? 2 << (i - 1) : 1)});  // (h: across only, see MakeSize)
      l.textures.push_back({kDone[i], F::kRgba16F, div, 0, 0});
      l.passes.push_back({"magic_blur", kAcross[i], i ? kDone[i - 1] : "frame", {kStep[i], 0, 0, 0}});
      l.passes.push_back({"magic_blur", kDone[i], kAcross[i], {0, kStep[i], i ? 0 : intensity, 0}});
    }
    l.textures.push_back({"m_light", F::kR16F, 0, 256, 256, 8});
    l.textures.push_back({"m_eye", F::kR32F, 0, 1, 1, 1, true});
    l.passes.push_back({"magic_blend", "frame", "frame m1 m2 m3 m4 m5 m6 m7 m8 m_eye", {0.814f, 0, 0, 0}});
    l.passes.push_back({"average", "m_light", "frame", {0.2126f, 0.7152f, 0.0722f, 0}});
    l.passes.push_back({"adapt", "m_eye", "m_light m_eye", {0, 7, 0.1f, 0}});
  };
  auto ambient = [](Look& l, float intensity) {
    l.textures.push_back({"al_a", F::kRgba16F, 16, 0, 0});
    l.textures.push_back({"al_b", F::kRgba16F, 16, 0, 0});
    l.passes.push_back({"ambient_high", "al_a", "frame"});
    for (int i = 0; i < 12; i++) {
      l.passes.push_back({"ambient_blur", "al_b", "al_a", {16, 0, 0, 0}});
      l.passes.push_back({"ambient_blur", "al_a", "al_b", {0, 16, 0, 0}});
    }
    l.passes.push_back({"ambient_blend", "frame", "frame al_a", {intensity, 0, 0, 0}});
  };
  auto neo = [](Look& l) {
    l.textures.push_back({"n_down", F::kRgba16F, 0, 512, 512, 7});
    l.textures.push_back({"n_a", F::kRgba16F, 2, 0, 0});
    l.textures.push_back({"n_b", F::kRgba16F, 2, 0, 0});
    l.passes.push_back({"neo_down", "n_down", "frame:s depth"});
    l.passes.push_back({"neo_split", "n_a", "n_down"});
    l.passes.push_back({"neo_blur", "n_b", "n_a", {2, 0, 0, 0}});
    l.passes.push_back({"neo_blur", "n_a", "n_b", {0, 2, 0, 0}});
    l.passes.push_back({"neo_join", "n_b", "n_a"});
    l.passes.push_back({"neo_blend", "frame:s", "frame:s n_b"});
  };
  {
    Look l{"ucve"};
    l.textures = {{"c_blur", F::kR8, -2, 0, 0}, {"c_cues", F::kR8, -1, 0, 0, 2}};
    l.passes = {{"biaa", "frame", "frame"},
                {"cues_blur", "c_blur", "frame"},
                {"cues", "c_cues", "frame c_blur"},
                {"cues_blend", "frame", "frame c_cues depth"},
                {"smart_sharp", "frame:s", "frame:s depth"},
                {"cas", "frame:s", "frame:s"},
                {"prism", "frame", "frame", {-9, 2.05f, 12, 0}}};
    all.push_back(l);
  }
  {
    Look l{"cinematic"};
    l.passes.push_back({"technicolor", "frame", "frame"});
    tonemap(l, 0.552f, 0.015625f);  // (2^-6)
    static const char *kBlur[5] = {"a0", "a1", "a2", "a3", "a4"}, *kAlt[5] = {"a0b", "a1b", "a2b", "a3b", "a4b"};
    static const float kWide[5] = {0.5f, 1, 1, 2, 3};
    for (int i = 0; i < 5; i++) {
      l.textures.push_back({kBlur[i], F::kRgba16F, float(2 << i), 0, 0});
      l.textures.push_back({kAlt[i], F::kRgba16F, float(2 << i), 0, 0});
    }
    l.textures.push_back({"a_light", F::kR16F, 0, 512, 512, 10});
    l.textures.push_back({"a_eye", F::kR32F, 0, 1, 1, 1, true});
    l.passes.push_back({"arcane_light", "a0b", "frame:s"});
    l.passes.push_back({"average", "a_light", "a0b", {0.2126f, 0.7152f, 0.0722f, 0}});
    l.passes.push_back({"adapt", "a_eye", "a_light a_eye", {0.6f, 9, 0, 0}});
    for (int i = 0; i < 5; i++) {
      const float px = float(2 << i);
      l.passes.push_back({"arcane_box", kBlur[i], i ? kBlur[i - 1] : "a0b", {px * 2, px * 2, 0, 0}});
      for (int twice = 0; twice < 2; twice++) {
        l.passes.push_back({"arcane_blur", kAlt[i], kBlur[i], {px * kWide[i], 0, 0, 0}});
        l.passes.push_back({"arcane_blur", kBlur[i], kAlt[i], {0, px * kWide[i], 0, 0}});
      }
    }
    l.passes.push_back({"arcane_blend", "frame:s", "frame:s a0 a1 a2 a3 a4 a_eye"});
    l.passes.push_back({"colourful", "frame", "frame", {-0.12f, 0, 0, 0}});
    l.textures.push_back({"l_table", F::kRgba8, 0, 4096, 64});
    l.passes.push_back({"lightroom_table", "l_table", "", {0, 0, 0, 0}, true});
    l.passes.push_back({"lightroom", "frame", "frame l_table"});
    ambient(l, 8);
    l.passes.push_back({"prism", "frame", "frame", {15, 3.44f, 18, 0}});
    all.push_back(l);
  }
  struct Sunny { const char* name; float colour, light; };
  for (const Sunny& s : {Sunny{"sunny", -0.12f, 2.535f}, Sunny{"sunny_cold", 0.06f, 4.394f}, Sunny{"sunny_bloomy", -0.12f, 6.986f}}) {
    Look l{s.name};
    tonemap(l, 0.394f, 0.10424053f);  // (2^-3.262)
    magic(l, 0.423f);
    l.passes.push_back({"colourful", "frame", "frame", {s.colour, 0, 0, 0}});
    ambient(l, s.light);
    l.passes.push_back({"prism", "frame", "frame", {15, 3.44f, 18, 0}});
    all.push_back(l);
  }
  {
    Look l{"noon"};
    tonemap(l, 0.94f, 0.05815274f);  // (2^-4.104)
    ambient(l, 2.197f);
    neo(l);
    l.passes.push_back({"prism", "frame", "frame", {15, 3.44f, 18, 0}});
    magic(l, 0.197f);
    l.passes.push_back({"multilut", "frame", "frame lut", {0.769f, 0.141f, 0, 0}});
    l.lut = true;
    all.push_back(l);
  }
  {
    Look l{"noon_wet"};
    l.textures = {{"w_a", F::kR8, 2, 0, 0}, {"w_b", F::kR8, 2, 0, 0}, {"w_c", F::kR8, 4, 0, 0}};
    l.passes = {{"wet", "frame", "frame depth"},
                {"clarity_blur", "w_a", "frame", {3, 0, 0, 0}},
                {"clarity_blur", "w_b", "w_a", {0, 3, 1, 0}},
                {"clarity_blur", "w_c", "w_b", {3, 0, 1, 0}},
                {"clarity", "frame", "frame w_c", {0, 3, 0, 0}}};
    tonemap(l, 0.772f, 0.06839329f);  // (2^-3.87)
    ambient(l, 2.197f);
    neo(l);
    l.passes.push_back({"prism", "frame", "frame", {15, 3.44f, 18, 0}});
    magic(l, 0.197f);
    all.push_back(l);
  }
  return all;
}

inline const Shader* FindShader(const std::string& name) {
  for (const Shader& s : kShaders)
    if (name == s.name) return &s;
  return nullptr;
}

// A texture's size for a frame of drawnW x drawnH shown as wide as `aspect` says.
inline void TextureSize(const Texture& t, uint32_t drawnW, uint32_t drawnH, float aspect, uint32_t& w, uint32_t& h) {
  if (!t.div) {
    w = t.w, h = t.h;
    return;
  }
  const float refH = 1080, refW = refH * aspect;
  if (t.div < 0) {
    w = uint32_t(float(drawnW) / -t.div), h = uint32_t(float(drawnH) / -t.div);
  } else {
    w = uint32_t(refW / t.div + 0.01f), h = uint32_t(refH / t.div + 0.01f);
    // (blurred across only: as tall as what it is made from)
    if (t.h) h = t.h > 1 ? uint32_t(refH / float(t.h) + 0.01f) : drawnH;
  }
  if (!w) w = 1;
  if (!h) h = 1;
}

// The pass's own numbers: a step for a blur is given in pixels of 1080 lines.
inline bool StepInPixels(const std::string& shader) {
  return shader == "magic_blur" || shader == "ambient_blur" || shader == "arcane_blur" || shader == "arcane_box" || shader == "neo_blur" ||
         shader == "clarity_blur" || shader == "clarity";
}

inline Args MakeArgs(const Pass& p, uint32_t drawnW, uint32_t drawnH, float aspect, double seconds, double clock, bool first) {
  const float rw = 1.f / (1080.f * aspect), rh = 1.f / 1080.f;
  const double turn = clock / 9.7;  // AmbientLight's wave: 0 to 6.28 and back, ~10 s each way
  const double part = turn - 2 * double(int64_t(turn / 2));
  Args a = {{1.f / float(drawnW), 1.f / float(drawnH), rw, rh},
            {float(seconds), float(6.28 * (part < 1 ? part : 2 - part)), aspect, first ? 1.f : 0.f},
            {p.p[0], p.p[1], p.p[2], p.p[3]}};
  if (StepInPixels(p.shader)) a.p[0] *= rw, a.p[1] *= rh;
  return a;
}

// A look's shaders as one Metal library: fragment functions look_<shader>. `filterDepth`: the GPU can filter 32-bit floats.
inline std::string Msl(const Look& look, bool filterDepth) {
  std::string t = R"(#include <metal_stdlib>
using namespace metal;
#define FN static
#define F2(x) float2(x)
#define F3(x) float3(x)
#define F4(x) float4(x)
struct Args { float4 k0, k1, p; };
struct VOut { float4 pos [[position]]; float2 uv; };
#define PX k.k0.xy
#define REF k.k0.zw
#define DT k.k1.x
#define WAVE k.k1.y
#define ASPECT k.k1.z
#define FIRST k.k1.w
#define P k.p
#define TEX(n, q) t##n.sample(clamped, q, level(0.0f))
#define TEXL(n, q, l) t##n.sample(clamped, q, level(l))
#define TEXN(n, q) t##n.sample(nearest, q, level(0.0f))
#define TEXM(n, q) t##n.sample(mirrored, q, level(0.0f))
constexpr sampler clamped(filter::linear, mip_filter::linear, address::clamp_to_edge);
constexpr sampler nearest(filter::nearest, address::clamp_to_edge);
constexpr sampler mirrored(filter::linear, address::mirrored_repeat);
)";
  t += std::string("#define TEXD(n, q) t##n.sample(") + (filterDepth ? "clamped" : "nearest") + ", q, level(0.0f))\n";
  t += kCommon;
  std::string made = " ";
  for (const Pass& p : look.passes) {
    const Shader* s = FindShader(p.shader);
    if (!s || made.find(" " + std::string(p.shader) + " ") != std::string::npos) continue;
    made += std::string(p.shader) + " ";
    t += "fragment float4 look_" + std::string(p.shader) + "(VOut in [[stage_in]], constant Args& k [[buffer(0)]]";
    for (int i = 0; i < s->textures; i++) t += ",\n    texture2d<float> t" + std::to_string(i) + " [[texture(" + std::to_string(i) + ")]]";
    t += ") {\n  float2 uv = in.uv;\n  float4 o;\n";
    t += s->code;
    t += "\n  return o;\n}\n#undef GREY\n#undef AT\n#undef FARNESS\n#undef PLACE\n";
  }
  return t;
}

}  // namespace ps::looks
