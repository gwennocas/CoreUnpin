// RCAS sharpening from AMD FidelityFX Super Resolution 1 (ffx_fsr1.h), reduced to the 32-bit path.
// Copyright (c) 2021 Advanced Micro Devices, Inc. MIT License, see THIRD_PARTY_LICENSES.txt.
#pragma once
constexpr char kRcasHlsl[] = R"(
Texture2D<float4> src : register(t0);
cbuffer C : register(b0) { float amount; };          // 0 = none, 1 = AMD's maximum
float4 VS(uint id : SV_VertexID) : SV_Position {     // one triangle covering the screen
    return float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0, 1);
}
float3 At(int2 p) { uint w, h; src.GetDimensions(w, h); return src.Load(int3(clamp(p, 0, int2(w, h) - 1), 0)).rgb; }
float4 PS(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy);
    float3 b = At(p + int2(0, -1)), d = At(p + int2(-1, 0)), e = At(p), f = At(p + int2(1, 0)), h = At(p + int2(0, 1));
    float3 mn = min(min(b, d), min(f, h)), mx = max(max(b, d), max(f, h));
    float3 hitMin = min(mn, e) / max(4 * mx, 1e-5);           // guards keep pure black and white free of 0/0
    float3 hitMax = (1 - max(mx, e)) / min(4 * mn - 4, -1e-5);
    float3 l = max(-hitMin, hitMax);
    float lobe = max(-0.1875, min(max(l.r, max(l.g, l.b)), 0)) * amount;
    return float4((lobe * (b + d + h + f) + e) / (4 * lobe + 1), 1);
}
)";
