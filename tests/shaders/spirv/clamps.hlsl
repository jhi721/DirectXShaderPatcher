// Source of the .spvasm files here, each by three compilers: dxc, glslang and fxc with DXVK 3's translation of its DXBC.
// The number is CASE.
Texture2D<float4> t : register(t0);
SamplerState s : register(s0);
cbuffer C : register(b0) {
  float4 a;
  float4 b;
};

float4 main(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float4 c = t.Sample(s, uv);
#if CASE == 1  // The clamp is on a loaded value.
  return float4(saturate(c.xyz), c.w);
#elif CASE == 2  // The clamp is on a calculation and does alpha too.
  return saturate(c * a + b);
#else  // The clamp is in a branch.
  [branch] if (a.x > 0) {
    c.xyz = saturate(c.xyz * b.xyz + t.SampleLevel(s, uv * 2, 0).xyz);
  }
  return float4(c.xyz, 1);
#endif
}
