// The shaders of spirv_parity_test, one entry point each. build_parity_fixtures.py compiles them for all three backends.
#ifdef __spirv__
#define LOCATION(number) [[vk::location(number)]]
#define BINDING(number) [[vk::binding(number, 0)]]
#else
#define LOCATION(number)
#define BINDING(number)
#endif

struct Vertex {
  float4 position : SV_Position;
  LOCATION(0) float4 color : TEXCOORD0;
};
struct WideVertex {
  Vertex vertex;
  LOCATION(5) float4 extra : TEXCOORD5;
};

struct Light {
  float red;
  float green;
  float blue;
};

BINDING(0) cbuffer Frame : register(b0) {
  float4 tint;
  float3 offset;
  uint mode;
};
BINDING(1) Texture2D<float4> scene : register(t0);
BINDING(2) Texture3D<float4> grade : register(t2);
BINDING(3) SamplerState point_clamp : register(s0);
BINDING(4) RWByteAddressBuffer log : register(u1);
BINDING(5) StructuredBuffer<Light> lights : register(t3);

// Two triangles, one for each half of the target. Each vertex has a w of its own, so an interpolation mode shows.
Vertex Corner(uint id) {
  const float2 corners[3] = {float2(0, 5), float2(0, -5), float2(5, 0)};
  const uint corner = id % 3;
  const float w = float(1U << corner);
  Vertex result;
  result.position = float4(corners[corner] * float2(id < 3 ? -1 : 1, 1), 0.5, 1) * w;
  result.color = float4(corner * 0.75, 1.5 - (corner * 0.5), id * 0.125, 0.25 + (corner * 0.25));
  return result;
}

Vertex vertex(uint id : SV_VertexID) { return Corner(id); }

WideVertex vertex_wide(uint id : SV_VertexID) {
  WideVertex result;
  result.vertex = Corner(id);
  result.extra = float4(id, (id % 3) * (id % 3), 1, 6.0 - id);
  return result;
}

// For a pixel shader that doesn't get its position.
struct LastVertex {
  LOCATION(0) float4 color : TEXCOORD0;
  float4 position : SV_Position;
};

LastVertex vertex_last(uint id : SV_VertexID) {
  LastVertex result;
  result.color = Corner(id).color;
  result.position = Corner(id).position;
  return result;
}

// ── Pixels ──

float4 plain(Vertex input) : SV_Target0 { return input.color * tint; }

float4 bare(LOCATION(0) float4 color : TEXCOORD0) : SV_Target0 { return color * tint; }

float4 clamped(Vertex input) : SV_Target0 { return saturate(input.color * tint); }

// Ends in two places.
float4 early(Vertex input) : SV_Target0 {
  [branch] if (input.position.x < 1.0) {
    log.Store(0, 7);
    return input.color + tint;
  }
  return input.color * tint;
}

// Writes where nobody has written, one number for each pixel.
float4 logged(Vertex input) : SV_Target0 {
  const uint place = (uint(input.position.y) * 4 + uint(input.position.x)) * 4;
  log.Store(place, asuint(input.color.x));
  return input.color;
}

float4 cut(Vertex input) : SV_Target0 {
  if (input.color.y * tint.w < 2.6) discard;
  return input.color;
}

// Two textures that differ in their kind, and a buffer.
float4 graded(Vertex input) : SV_Target0 {
  const float4 color = scene.SampleLevel(point_clamp, input.position.xy * 0.25, 0);
  return grade.SampleLevel(point_clamp, color.xyz, 0) + float4(float3(lights[1].red, lights[1].green, lights[1].blue) * offset, 0);
}

// ── The calculation of a dithering fix ──

// The texture coordinate, the opacity and the brightness. The pixel shader doesn't get its position.
struct DitherVertex {
  LOCATION(0) float4 surface : TEXCOORD0;
  float4 position : SV_Position;
};

DitherVertex vertex_dither(uint id : SV_VertexID) {
  DitherVertex result;
  result.position = float4(Corner(id).position.xy / float(1U << (id % 3)), 0.5, 1);
  result.surface = float4(result.position.xy * float2(0.5, -0.5) + 0.5, 0.5 + (result.position.x * 0.5), 0.75);
  return result;
}

// Draws as many of the 16 pixels of a pattern as the opacity says.
float4 dithered(LOCATION(0) float4 surface : TEXCOORD0) : SV_Target0 {
  const uint2 cell = uint2(surface.xy * 4.0);
  const uint mixed = cell.x ^ cell.y;
  const uint phase = ((mixed & 1) << 3) | ((cell.y & 1) << 2) | (mixed & 2) | ((cell.y >> 1) & 1);
  if (phase >= uint(round(surface.z * 16.0))) discard;
  return float4(surface.www, 1);
}
