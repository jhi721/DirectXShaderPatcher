#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

// Macros of windows.h with common names.
#undef far
#undef interface
#undef near

#include "tests/helper/SpirvInterpreter.hpp"

// One scene for the shaders of all three backends: D3D12 on WARP draws it with DXBC and DXIL, the interpreter with SPIR-V.
// Two triangles on a small target, and resources with the same numbers for each.
namespace parity {

using Bytes = std::vector<uint8_t>;
using Four = std::array<double, 4>;

inline constexpr uint32_t kSize = 4;  ///< Of the target, both ways.
inline constexpr uint32_t kPixels = kSize * kSize;
inline constexpr uint32_t kSamples = 4;
inline constexpr double kEmpty = -1.0;  ///< What the targets are cleared to.

/// @brief What a texture, a buffer or a sampler has. A texture has one level.
struct Resource {
  std::string kind = "Texture2D";            ///< As in recipes, also `CBuffer`, `Sampler` and `ComparisonSampler`.
  std::array<uint32_t, 3> size = {1, 1, 1};  ///< Of a texture, with the layers last, 6 for a cube. Of a typed buffer the first.
  std::vector<uint32_t> words = {};          ///< Texels by row and layer. One with samples has one texel for each layer, with other numbers in each sample.
  uint32_t components = 4;                   ///< Of a texel: 4 or 1.
  bool is_float = true;
  bool is_uav = false;
  uint32_t stride = 0;       ///< Of a structured buffer.
  bool has_counter = false;  ///< D3D's, SPIR-V has none.

  bool Is(std::string_view part) const { return kind.contains(part); }
  bool IsSampler() const { return Is("Sampler"); }
  bool IsBuffer() const { return Is("Buffer"); }
  uint32_t Dimensions() const { return Is("3D") || Is("Cube") ? 3 : Is("1D") || IsBuffer() ? 1
                                                                                           : 2; }
  uint32_t Coordinates() const { return Dimensions() + (Is("Array") ? 1 : 0); }
  uint32_t Layers() const { return Is("Array") || Is("Cube") ? size[2] : 1; }

  double Number(uint32_t texel, uint32_t component) const {
    if (component >= components) return component == 3 ? 1.0 : 0.0;
    const uint32_t word = words.at((texel * components) + component);
    return is_float ? std::bit_cast<float>(word) : static_cast<double>(word);
  }
};

inline uint32_t Bits(double number) { return std::bit_cast<uint32_t>(static_cast<float>(number)); }

/// @brief A texture whose texels are all different.
inline Resource Texture(const std::string& kind, uint32_t width, uint32_t height = 1, uint32_t depth = 1, uint32_t components = 4) {
  Resource texture{.kind = kind, .size = {width, height, depth}, .components = components};
  const uint32_t texels = texture.Is("MS") ? texture.Layers() * kSamples : width * height * depth;
  for (uint32_t i = 0; i < texels * components; ++i) texture.words.push_back(Bits(((i * 37) % 101) * 0.03125));
  return texture;
}

/// @brief Where a resource is. In D3D a register of its class and a space, in SPIR-V a binding and a set.
struct Place {
  uint32_t index = 0;
  uint32_t space = 0;
};

struct Bound {
  Resource resource;
  Place place;
};
using Bindings = std::map<std::string, Bound>;

struct Drawn {
  std::array<std::vector<Four>, 2> targets;
  std::vector<double> depth;
  std::map<std::string, std::vector<uint32_t>> uavs;  ///< The words, by the binding's name.
  std::map<std::string, uint32_t> counters;
};

// ── Triangles ───────────────────────────────────────────────────────────────

struct Fragment {
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t primitive = 0;
  bool is_front = false;
  std::array<double, 3> screen = {};       ///< The weights of the triangle's vertices, linear on the screen.
  std::array<double, 3> perspective = {};  ///< The same with their w.
  double depth = 0.0;
  double w = 0.0;

  Four Mix(std::span<const Four, 3> vertices, const std::array<double, 3>& weights) const {
    Four mixed = {};
    for (size_t vertex = 0; vertex < 3; ++vertex) {
      for (size_t i = 0; i < 4; ++i) mixed[i] += vertices[vertex][i] * weights[vertex];
    }
    return mixed;
  }
};

/// @brief A triangle at a point of the target, in pixels.
inline Fragment FragmentAt(std::span<const Four> positions, uint32_t primitive, double x, double y) {
  const std::span<const Four, 3> vertices(positions.data() + (primitive * 3), 3);
  std::array<std::array<double, 2>, 3> corners;
  for (size_t i = 0; i < 3; ++i) corners[i] = {vertices[i][0] / vertices[i][3], vertices[i][1] / vertices[i][3]};
  const auto area = [](const std::array<double, 2>& a, const std::array<double, 2>& b, const std::array<double, 2>& c) { return ((b[0] - a[0]) * (c[1] - a[1])) - ((b[1] - a[1]) * (c[0] - a[0])); };
  const double all = area(corners[0], corners[1], corners[2]);
  Fragment fragment{.x = static_cast<uint32_t>(x), .y = static_cast<uint32_t>(y), .primitive = primitive, .is_front = all < 0.0};
  const std::array<double, 2> point = {(x / kSize * 2.0) - 1.0, 1.0 - (y / kSize * 2.0)};
  double inverse = 0.0;
  for (size_t i = 0; i < 3; ++i) {
    fragment.screen[i] = area(point, corners[(i + 1) % 3], corners[(i + 2) % 3]) / all;
    inverse += fragment.screen[i] / vertices[i][3];
    fragment.depth += fragment.screen[i] * vertices[i][2] / vertices[i][3];
  }
  fragment.w = 1.0 / inverse;
  for (size_t i = 0; i < 3; ++i) fragment.perspective[i] = fragment.screen[i] / vertices[i][3] * fragment.w;
  return fragment;
}

/// @brief The pixels of the triangles, by D3D's rules: y points up, and a triangle that turns clockwise is a front.
inline std::vector<Fragment> Rasterize(std::span<const Four> positions) {
  std::vector<Fragment> fragments;
  for (uint32_t primitive = 0; primitive < positions.size() / 3; ++primitive) {
    for (uint32_t pixel = 0; pixel < kPixels; ++pixel) {
      const Fragment fragment = FragmentAt(positions, primitive, (pixel % kSize) + 0.5, (pixel / kSize) + 0.5);
      if (std::ranges::all_of(fragment.screen, [](double weight) { return weight > 0.0; })) fragments.push_back(fragment);
    }
  }
  return fragments;
}

// ── SPIR-V ──────────────────────────────────────────────────────────────────

/// @brief What an instruction gets from a texture, with a sampler that takes the nearest texel and clamps coordinates.
inline std::vector<double> ReadTexture(const Resource& texture, uint32_t opcode, std::span<const double> access) {
  const auto fail = [](const std::string& what) { throw std::runtime_error("scene: " + what); };
  if (opcode == SpvOpImageQuerySizeLod || opcode == SpvOpImageQuerySize) {
    std::vector<double> size(texture.size.begin(), texture.size.end());
    if (texture.Is("1D")) size.erase(size.begin() + 1);
    return size;
  }
  if (opcode == SpvOpImageQueryLevels) return {1.0};
  if (opcode == SpvOpImageQuerySamples) return {static_cast<double>(kSamples)};
  std::vector<double> at(access.begin(), access.begin() + texture.Coordinates());
  size_t next = at.size();
  const bool compares = opcode == SpvOpImageDrefGather || opcode == SpvOpImageSampleDrefImplicitLod || opcode == SpvOpImageSampleDrefExplicitLod;
  const bool gathers = opcode == SpvOpImageGather || opcode == SpvOpImageDrefGather;
  const double extra = compares || gathers ? access[next++] : 0.0;
  std::array<double, 3> offset = {};
  uint32_t sample = 0;
  while (next < access.size()) {
    const auto operand = static_cast<uint32_t>(access[next++]);
    const bool is_offset = operand == SpvImageOperandsConstOffsetMask || operand == SpvImageOperandsOffsetMask;
    const size_t count = operand == SpvImageOperandsGradMask ? texture.Dimensions() * 2 : is_offset ? texture.Dimensions()
                                                                                                    : 1;
    if (is_offset) std::copy_n(access.begin() + next, count, offset.begin());
    if (operand == SpvImageOperandsLodMask && opcode == SpvOpImageFetch && access[next] != 0.0) fail("a texture has one level");
    if (operand == SpvImageOperandsSampleMask) sample = static_cast<uint32_t>(access[next]);
    if (sample >= kSamples) fail("no such sample");
    next += count;
  }
  double layer = texture.Is("Array") ? std::round(at.back()) : 0.0;
  if (texture.Is("Array")) at.pop_back();
  if (texture.Is("Cube")) {
    // The largest component is the face, the other two are the place on it.
    const auto largest = static_cast<size_t>(std::ranges::max_element(at, {}, [](double number) { return std::abs(number); }) - at.begin());
    const double sign = at[largest] < 0.0 ? -1.0 : 1.0;
    const std::array<std::array<double, 2>, 3> places = {{{-sign * at[2], -at[1]}, {at[0], sign * at[2]}, {sign * at[0], -at[1]}}};
    layer = (layer * 6.0) + (largest * 2.0) + (sign < 0.0 ? 1.0 : 0.0);
    at = {((places[largest][0] / std::abs(at[largest])) + 1.0) * 0.5, ((places[largest][1] / std::abs(at[largest])) + 1.0) * 0.5};
  }
  const auto texel = [&](double x, double y, double z) -> std::optional<uint32_t> {
    if (texture.Is("MS")) return (static_cast<uint32_t>(layer) * kSamples) + sample;
    const std::array<double, 3> place = {x, y, texture.Is("3D") ? z : layer};
    for (size_t i = 0; i < 3; ++i) {
      if (place[i] < 0.0 || place[i] >= texture.size[i]) return std::nullopt;
    }
    return static_cast<uint32_t>((((place[2] * texture.size[1]) + place[1]) * texture.size[0]) + place[0]);
  };
  at.resize(3);
  if (opcode == SpvOpImageFetch) {
    const auto found = texel(at[0] + offset[0], at[1] + offset[1], at[2] + offset[2]);
    std::vector<double> numbers(4);
    for (uint32_t i = 0; i < 4 && found; ++i) numbers[i] = texture.Number(*found, i);
    return numbers;
  }
  const auto clamped = [&](size_t axis, double add) { return std::clamp(std::floor((at[axis] * texture.size[axis]) + add) + offset[axis], 0.0, texture.size[axis] - 1.0); };
  layer = std::clamp(layer, 0.0, texture.Layers() - 1.0);
  const auto number = [&](uint32_t found, uint32_t component) { return compares ? (std::clamp(extra, 0.0, 1.0) <= texture.Number(found, 0) ? 1.0 : 0.0) : texture.Number(found, component); };
  std::vector<double> numbers;
  if (gathers) {
    for (const auto& [x, y] : {std::pair(-0.5, 0.5), std::pair(0.5, 0.5), std::pair(0.5, -0.5), std::pair(-0.5, -0.5)}) numbers.push_back(number(*texel(clamped(0, x), clamped(1, y), 0.0), static_cast<uint32_t>(extra)));
    return numbers;
  }
  const uint32_t found = *texel(clamped(0, 0.0), clamped(1, 0.0), texture.Is("3D") ? clamped(2, 0.0) : 0.0);
  for (uint32_t i = 0; i < 4; ++i) numbers.push_back(number(found, i));
  return numbers;
}

/// @brief Runs both modules in the interpreter.
inline Drawn DrawSpirv(const Bytes& vertex, const Bytes& pixel, const Bindings& bindings) {
  using dxp::spirv::ShaderProgram;
  spirv_test::World world;
  const auto place_of = [](const Bound& bound) { return spirv_test::World::PlaceOf(bound.place.space, bound.place.index); };
  const auto coordinate = [](const Resource& resource, uint32_t texel) {
    std::vector<double> at = {static_cast<double>(texel % resource.size[0])};
    if (resource.Dimensions() > 1) at.push_back(static_cast<double>(texel / resource.size[0] % resource.size[1]));
    if (resource.Coordinates() > at.size()) at.push_back(static_cast<double>(texel / (resource.size[0] * resource.size[1])));
    return at;
  };
  const auto texel_place = [&](const Bound& bound, uint32_t texel) {
    std::vector<double> place = coordinate(bound.resource, texel);
    place.insert(place.begin(), place_of(bound));
    return place;
  };
  for (const auto& [name, bound] : bindings) {
    const Resource& resource = bound.resource;
    if (resource.Is("RawBuffer") || resource.Is("StructuredBuffer") || resource.Is("CBuffer")) {
      for (uint32_t i = 0; i < resource.words.size(); ++i) world.words[{place_of(bound), i * 4}] = resource.words[i];
    } else if (resource.is_uav) {
      for (uint32_t i = 0; i < resource.words.size() / resource.components; ++i) {
        spirv_test::Value& texel = world.texels[texel_place(bound, i)];
        for (uint32_t k = 0; k < 4; ++k) texel.parts.push_back({.number = resource.Number(i, k)});
      }
    }
  }
  world.image = [&](uint32_t opcode, uint32_t image, uint32_t sampler, const std::vector<double>& access) {
    const Resource* found = nullptr;
    const Resource* with = nullptr;
    for (const auto& [name, bound] : bindings) {
      if (place_of(bound) == image) found = &bound.resource;
      if (place_of(bound) == sampler && bound.resource.IsSampler()) with = &bound.resource;
    }
    if (found == nullptr) throw std::runtime_error("scene: there is no image");
    const bool samples = opcode >= SpvOpImageSampleImplicitLod && opcode <= SpvOpImageSampleDrefExplicitLod;
    const bool compares = opcode == SpvOpImageSampleDrefImplicitLod || opcode == SpvOpImageSampleDrefExplicitLod || opcode == SpvOpImageDrefGather;
    if ((samples || compares) && (with == nullptr || with->Is("Comparison") != compares)) throw std::runtime_error("scene: it isn't the right sampler");
    return ReadTexture(*found, opcode, access);
  };

  const auto numbers_of = [](const spirv_test::Value& value) {
    std::vector<double> numbers;
    if (value.parts.empty()) numbers.push_back(value.number);
    for (const auto& part : value.parts) numbers.push_back(part.number);
    return numbers;
  };
  const auto decoration = [](const ShaderProgram& program, uint32_t id, SpvDecoration what) { return program.FindDecoration(id, what); };

  const auto vertex_program = ShaderProgram::FromBytes(vertex);
  if (!vertex_program) throw std::runtime_error(vertex_program.error());
  std::vector<Four> positions;
  std::map<uint32_t, std::vector<Four>> varyings;  // By location.
  for (uint32_t id = 0; id < 6; ++id) {
    world.input = [&](const ShaderProgram& program, uint32_t variable) {
      if (decoration(program, variable, SpvDecorationBuiltIn) != SpvBuiltInVertexIndex) throw std::runtime_error("scene: a vertex only has its index");
      return std::vector<double>{static_cast<double>(id)};
    };
    positions.emplace_back();
    spirv_test::Interpreter interpreter(*vertex_program, world);
    for (const auto& [variable, value] : interpreter.Run()) {
      const std::vector<double> numbers = numbers_of(value);
      const auto location = decoration(*vertex_program, variable, SpvDecorationLocation);
      if (location) varyings[*location].resize(positions.size());
      if (!location && decoration(*vertex_program, variable, SpvDecorationBuiltIn) != SpvBuiltInPosition) continue;
      Four& to = location ? varyings[*location].back() : positions.back();
      std::ranges::copy(numbers, to.begin() + decoration(*vertex_program, variable, SpvDecorationComponent).value_or(0));
    }
  }

  const auto pixel_program = ShaderProgram::FromBytes(pixel);
  if (!pixel_program) throw std::runtime_error(pixel_program.error());
  Drawn drawn;
  for (auto& target : drawn.targets) target.assign(kPixels, {kEmpty, kEmpty, kEmpty, kEmpty});
  drawn.depth.assign(kPixels, 0.0);
  for (const Fragment& fragment : Rasterize(positions)) {
    world.input = [&](const ShaderProgram& program, uint32_t variable) -> std::vector<double> {
      if (const auto built_in = decoration(program, variable, SpvDecorationBuiltIn)) {
        switch (*built_in) {
          case SpvBuiltInFragCoord:
            return {fragment.x + 0.5, fragment.y + 0.5, fragment.depth, 1.0 / fragment.w};
          case SpvBuiltInFrontFacing:
            return {fragment.is_front ? 1.0 : 0.0};
          case SpvBuiltInPrimitiveId:
            return {static_cast<double>(fragment.primitive)};
          case SpvBuiltInSampleId:
            return {0.0};
          default:
            throw std::runtime_error("scene: a built-in it doesn't have");
        }
      }
      const auto location = decoration(program, variable, SpvDecorationLocation);
      if (!location || !varyings.contains(*location)) throw std::runtime_error("scene: the vertex shader doesn't write an input");
      const std::span<const Four, 3> vertices(varyings[*location].data() + (fragment.primitive * 3), 3);
      Four numbers = vertices[0];
      const Fragment moved = FragmentAt(positions, fragment.primitive, fragment.x + 0.5 + world.offset[0], fragment.y + 0.5 + world.offset[1]);
      if (!decoration(program, variable, SpvDecorationFlat)) numbers = fragment.Mix(vertices, decoration(program, variable, SpvDecorationNoPerspective) ? moved.screen : moved.perspective);
      return {numbers.begin() + decoration(program, variable, SpvDecorationComponent).value_or(0), numbers.end()};
    };
    const uint32_t at = (fragment.y * kSize) + fragment.x;
    spirv_test::Interpreter interpreter(*pixel_program, world);
    const auto outputs = interpreter.Run();
    if (interpreter.Discarded()) continue;
    drawn.depth[at] = fragment.depth;
    for (const auto& [variable, value] : outputs) {
      const std::vector<double> numbers = numbers_of(value);
      const auto location = decoration(*pixel_program, variable, SpvDecorationLocation);
      if (location && *location < drawn.targets.size()) std::ranges::copy(numbers, drawn.targets[*location][at].begin());
      if (decoration(*pixel_program, variable, SpvDecorationBuiltIn) == SpvBuiltInFragDepth) drawn.depth[at] = numbers[0];
    }
  }

  for (const auto& [name, bound] : bindings) {
    const Resource& resource = bound.resource;
    if (!resource.is_uav) continue;
    std::vector<uint32_t>& words = drawn.uavs[name];
    for (uint32_t i = 0; i < resource.words.size(); ++i) {
      if (resource.Is("RawBuffer") || resource.Is("StructuredBuffer")) {
        words.push_back(world.words[{place_of(bound), i * 4}]);
        continue;
      }
      const double number = world.texels.at(texel_place(bound, i / resource.components)).parts.at(i % resource.components).number;
      words.push_back(resource.is_float ? Bits(number) : static_cast<uint32_t>(number));
    }
  }
  return drawn;
}

// ── DXBC and DXIL ───────────────────────────────────────────────────────────

inline void CheckResult(HRESULT result, const char* what) {
  if (FAILED(result)) throw std::runtime_error(std::format("D3D12: {} gives 0x{:08x}", what, static_cast<uint32_t>(result)));
}

/// @brief D3D12's software adapter, with the debug layer when it's installed.
class Warp {
 public:
  template <typename T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;

  Warp() {
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)))) return;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device_)))) return;
    device_.As(&messages_);
    const D3D12_COMMAND_QUEUE_DESC queue{};
    CheckResult(device_->CreateCommandQueue(&queue, IID_PPV_ARGS(&queue_)), "a queue");
    CheckResult(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "a fence");
  }

  bool Exists() const { return device_ != nullptr; }

  Drawn Draw(const Bytes& vertex, const Bytes& pixel, const Bindings& bindings, uint32_t targets) {
    keep_.clear();
    CheckResult(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator_)), "an allocator");
    CheckResult(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator_.Get(), nullptr, IID_PPV_ARGS(&list_)), "a list");

    // Each resource has a table of its own, so a root signature is a list of the bindings.
    std::vector<D3D12_DESCRIPTOR_RANGE> ranges;
    std::vector<D3D12_STATIC_SAMPLER_DESC> samplers;
    ranges.reserve(bindings.size());
    const uint32_t step = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const ComPtr<ID3D12DescriptorHeap> views = Heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, static_cast<uint32_t>(bindings.size()), true);
    struct Written {
      std::string name;
      ComPtr<ID3D12Resource> resource;
      ComPtr<ID3D12Resource> counter;
    };
    std::vector<Written> written;
    for (const auto& [name, bound] : bindings) {
      const Resource& resource = bound.resource;
      if (resource.IsSampler()) {
        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = resource.Is("Comparison") ? D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.ComparisonFunc = resource.Is("Comparison") ? D3D12_COMPARISON_FUNC_LESS_EQUAL : D3D12_COMPARISON_FUNC_NEVER;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister = bound.place.index;
        sampler.RegisterSpace = bound.place.space;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        samplers.push_back(sampler);
        continue;
      }
      D3D12_CPU_DESCRIPTOR_HANDLE view = views->GetCPUDescriptorHandleForHeapStart();
      view.ptr += static_cast<size_t>(step) * ranges.size();
      ranges.push_back({resource.Is("CBuffer") ? D3D12_DESCRIPTOR_RANGE_TYPE_CBV : resource.is_uav ? D3D12_DESCRIPTOR_RANGE_TYPE_UAV
                                                                                                   : D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                        1, bound.place.index, bound.place.space, 0});
      Written made{.name = name, .resource = Upload(resource)};
      if (resource.has_counter) made.counter = Upload({.kind = "RawBuffer", .words = {0}, .is_uav = true});
      View(resource, made.resource.Get(), made.counter.Get(), view);
      if (resource.is_uav) written.push_back(std::move(made));
    }
    std::vector<D3D12_ROOT_PARAMETER> parameters;
    for (const D3D12_DESCRIPTOR_RANGE& range : ranges) {
      D3D12_ROOT_PARAMETER parameter{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL};
      parameter.DescriptorTable = {1, &range};
      parameters.push_back(parameter);
    }
    const D3D12_ROOT_SIGNATURE_DESC root_desc{static_cast<UINT>(parameters.size()), parameters.data(), static_cast<UINT>(samplers.size()), samplers.data(), D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> error;
    CheckResult(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error), "a serialized root signature");
    ComPtr<ID3D12RootSignature> root;
    CheckResult(device_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)), "a root signature");

    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root.Get();
    desc.VS = {vertex.data(), vertex.size()};
    desc.PS = {pixel.data(), pixel.size()};
    desc.RasterizerState = {.FillMode = D3D12_FILL_MODE_SOLID, .CullMode = D3D12_CULL_MODE_NONE, .DepthClipEnable = TRUE};
    desc.DepthStencilState = {.DepthEnable = TRUE, .DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL, .DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS};
    desc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    desc.SampleMask = ~0U;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = targets;
    for (uint32_t i = 0; i < targets; ++i) {
      desc.RTVFormats[i] = DXGI_FORMAT_R32G32B32A32_FLOAT;
      desc.BlendState.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    desc.SampleDesc.Count = 1;
    ComPtr<ID3D12PipelineState> pipeline;
    const HRESULT created = device_->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline));
    if (FAILED(created)) throw std::runtime_error(std::format("D3D12: the pipeline is refused (0x{:08x}) {}", static_cast<uint32_t>(created), Messages()));

    const ComPtr<ID3D12DescriptorHeap> target_views = Heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 2, false);
    const ComPtr<ID3D12DescriptorHeap> depth_views = Heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1, false);
    std::vector<ComPtr<ID3D12Resource>> drawn_to;
    const float empty[] = {static_cast<float>(kEmpty), static_cast<float>(kEmpty), static_cast<float>(kEmpty), static_cast<float>(kEmpty)};
    D3D12_CPU_DESCRIPTOR_HANDLE target_view = target_views->GetCPUDescriptorHandleForHeapStart();
    for (uint32_t i = 0; i < targets; ++i) {
      const D3D12_CLEAR_VALUE clear{DXGI_FORMAT_R32G32B32A32_FLOAT, {empty[0], empty[1], empty[2], empty[3]}};
      drawn_to.push_back(Create(TextureDesc(DXGI_FORMAT_R32G32B32A32_FLOAT, kSize, kSize, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RENDER_TARGET, &clear));
      D3D12_CPU_DESCRIPTOR_HANDLE view = target_view;
      view.ptr += static_cast<size_t>(i) * device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
      device_->CreateRenderTargetView(drawn_to.back().Get(), nullptr, view);
      list_->ClearRenderTargetView(view, empty, 0, nullptr);
    }
    D3D12_CLEAR_VALUE clear{.Format = DXGI_FORMAT_D32_FLOAT};
    clear.DepthStencil = {0.0F, 0};
    const ComPtr<ID3D12Resource> depth = Create(TextureDesc(DXGI_FORMAT_D32_FLOAT, kSize, kSize, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear);
    const D3D12_CPU_DESCRIPTOR_HANDLE depth_view = depth_views->GetCPUDescriptorHandleForHeapStart();
    device_->CreateDepthStencilView(depth.Get(), nullptr, depth_view);
    list_->ClearDepthStencilView(depth_view, D3D12_CLEAR_FLAG_DEPTH, 0.0F, 0, 0, nullptr);

    list_->OMSetRenderTargets(targets, &target_view, TRUE, &depth_view);
    const D3D12_VIEWPORT viewport{0, 0, kSize, kSize, 0, 1};
    const D3D12_RECT scissor{0, 0, kSize, kSize};
    list_->RSSetViewports(1, &viewport);
    list_->RSSetScissorRects(1, &scissor);
    list_->SetGraphicsRootSignature(root.Get());
    list_->SetPipelineState(pipeline.Get());
    ID3D12DescriptorHeap* heaps[] = {views.Get()};
    list_->SetDescriptorHeaps(1, heaps);
    for (uint32_t i = 0; i < parameters.size(); ++i) {
      D3D12_GPU_DESCRIPTOR_HANDLE table = views->GetGPUDescriptorHandleForHeapStart();
      table.ptr += static_cast<uint64_t>(step) * i;
      list_->SetGraphicsRootDescriptorTable(i, table);
    }
    list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list_->DrawInstanced(6, 1, 0, 0);

    std::vector<Copy> copies;
    for (const auto& target : drawn_to) copies.push_back(Read(target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET));
    copies.push_back(Read(depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE));
    for (const Written& made : written) {
      copies.push_back(Read(made.resource.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
      if (made.counter) copies.push_back(Read(made.counter.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
    }
    CheckResult(list_->Close(), "the list");
    ID3D12CommandList* lists[] = {list_.Get()};
    queue_->ExecuteCommandLists(1, lists);
    CheckResult(queue_->Signal(fence_.Get(), ++done_), "a signal");
    CheckResult(fence_->SetEventOnCompletion(done_, nullptr), "the wait");
    CheckResult(device_->GetDeviceRemovedReason(), "the device");
    if (const std::string messages = Messages(); !messages.empty()) throw std::runtime_error("D3D12: " + messages);

    Drawn drawn;
    auto copy = copies.begin();
    for (uint32_t i = 0; i < targets; ++i, ++copy) {
      const std::vector<uint32_t> words = Words(*copy);
      for (uint32_t pixel_index = 0; pixel_index < kPixels; ++pixel_index) {
        Four& four = drawn.targets[i].emplace_back();
        for (size_t k = 0; k < 4; ++k) four[k] = std::bit_cast<float>(words[(pixel_index * 4) + k]);
      }
    }
    for (const uint32_t word : Words(*copy++)) drawn.depth.push_back(std::bit_cast<float>(word));
    for (const Written& made : written) {
      drawn.uavs[made.name] = Words(*copy++);
      drawn.uavs[made.name].resize(bindings.at(made.name).resource.words.size());
      if (made.counter) drawn.counters[made.name] = Words(*copy++)[0];
    }
    return drawn;
  }

 private:
  struct Copy {
    ComPtr<ID3D12Resource> buffer;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    uint32_t rows = 1;
    uint64_t row_size = 0;
  };

  static DXGI_FORMAT FormatOf(const Resource& resource) {
    if (resource.components == 1) return resource.is_float ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R32_UINT;
    return resource.is_float ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R32G32B32A32_UINT;
  }

  static D3D12_RESOURCE_DESC TextureDesc(DXGI_FORMAT format, uint64_t width, uint32_t height, D3D12_RESOURCE_FLAGS flags) {
    return {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, width, height, 1, 1, format, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, flags};
  }

  static D3D12_RESOURCE_DESC BufferDesc(uint64_t size, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
    return {D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
  }

  ComPtr<ID3D12DescriptorHeap> Heap(D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t count, bool visible) {
    ComPtr<ID3D12DescriptorHeap> heap;
    const D3D12_DESCRIPTOR_HEAP_DESC desc{type, std::max(count, 1U), visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE};
    CheckResult(device_->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)), "a descriptor heap");
    keep_.push_back(heap);
    return heap;
  }

  ComPtr<ID3D12Resource> Create(const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear = nullptr) {
    ComPtr<ID3D12Resource> resource;
    const D3D12_HEAP_PROPERTIES heap{type};
    CheckResult(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, clear, IID_PPV_ARGS(&resource)), "a resource");
    keep_.push_back(resource);
    return resource;
  }

  void Change(ID3D12Resource* resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    list_->ResourceBarrier(1, &barrier);
  }

  ComPtr<ID3D12Resource> Upload(const Resource& resource) {
    const D3D12_RESOURCE_STATES state = resource.is_uav ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
    const D3D12_RESOURCE_FLAGS flags = resource.is_uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    if (resource.Is("MS")) return Fill(resource);
    const uint64_t bytes = resource.words.size() * 4;
    const auto fill = [](ID3D12Resource* buffer, const auto& write) {
      uint8_t* mapped = nullptr;
      CheckResult(buffer->Map(0, nullptr, reinterpret_cast<void**>(&mapped)), "a mapped buffer");
      write(mapped);
      buffer->Unmap(0, nullptr);
    };
    if (resource.IsBuffer()) {
      const uint64_t size = (bytes + 255) & ~uint64_t{255};
      const ComPtr<ID3D12Resource> source = Create(BufferDesc(size), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
      fill(source.Get(), [&](uint8_t* to) { std::memcpy(to, resource.words.data(), bytes); });
      if (!resource.is_uav) return source;
      const ComPtr<ID3D12Resource> buffer = Create(BufferDesc(size, flags), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
      list_->CopyBufferRegion(buffer.Get(), 0, source.Get(), 0, size);
      Change(buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, state);
      return buffer;
    }
    D3D12_RESOURCE_DESC desc = TextureDesc(FormatOf(resource), resource.size[0], resource.size[1], flags);
    desc.Dimension = resource.Is("3D") ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : resource.Is("1D") ? D3D12_RESOURCE_DIMENSION_TEXTURE1D
                                                                                                : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.DepthOrArraySize = static_cast<uint16_t>(resource.size[2]);
    const ComPtr<ID3D12Resource> texture = Create(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    const size_t row = resource.size[0] * resource.components;
    size_t next = 0;
    for (uint32_t layer = 0; layer < resource.Layers(); ++layer) {
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
      uint64_t size = 0;
      device_->GetCopyableFootprints(&desc, layer, 1, 0, &footprint, nullptr, nullptr, &size);
      const ComPtr<ID3D12Resource> source = Create(BufferDesc(size), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
      fill(source.Get(), [&](uint8_t* to) {
        for (uint32_t line = 0; line < footprint.Footprint.Height * footprint.Footprint.Depth; ++line, next += row) std::memcpy(to + (static_cast<size_t>(line) * footprint.Footprint.RowPitch), resource.words.data() + next, row * 4);
      });
      D3D12_TEXTURE_COPY_LOCATION from{source.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
      from.PlacedFootprint = footprint;
      D3D12_TEXTURE_COPY_LOCATION to{texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      to.SubresourceIndex = layer;
      list_->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }
    Change(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, state);
    return texture;
  }

  /// @brief Draws the numbers of its four root constants into each sample of a target.
  void PrepareFill(DXGI_FORMAT format) {
    const std::string_view source =
        "cbuffer Numbers : register(b0) { float4 numbers[4]; }"
        "float4 vertex(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0, 1); }"
        "float4 pixel(uint index : SV_SampleIndex) : SV_Target { return numbers[index]; }";
    const auto compile = [&](const char* entry, const char* target) {
      ComPtr<ID3DBlob> code;
      CheckResult(D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, entry, target, 0, 0, &code, nullptr), "a shader that fills samples");
      return code;
    };
    const ComPtr<ID3DBlob> vertex = compile("vertex", "vs_5_0");
    const ComPtr<ID3DBlob> pixel = compile("pixel", "ps_5_0");
    D3D12_ROOT_PARAMETER numbers{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL};
    numbers.Constants = {0, 0, kSamples * 4};
    const D3D12_ROOT_SIGNATURE_DESC root_desc{1, &numbers, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob;
    CheckResult(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr), "a serialized root signature");
    CheckResult(device_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&fill_root_)), "a root signature");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = fill_root_.Get();
    desc.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
    desc.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
    desc.RasterizerState = {.FillMode = D3D12_FILL_MODE_SOLID, .CullMode = D3D12_CULL_MODE_NONE};
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.SampleMask = ~0U;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = format;
    desc.SampleDesc.Count = kSamples;
    CheckResult(device_->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&fill_)), "a pipeline that fills samples");
  }

  /// @brief A texture with samples can't be copied from a buffer, so its layers are drawn. Needs four components.
  ComPtr<ID3D12Resource> Fill(const Resource& resource) {
    D3D12_RESOURCE_DESC desc = TextureDesc(FormatOf(resource), resource.size[0], resource.size[1], D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    desc.DepthOrArraySize = static_cast<uint16_t>(resource.size[2]);
    desc.SampleDesc.Count = kSamples;
    if (!fill_) PrepareFill(desc.Format);
    list_->SetGraphicsRootSignature(fill_root_.Get());
    list_->SetPipelineState(fill_.Get());
    list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(resource.size[0]), static_cast<float>(resource.size[1]), 0, 1};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(resource.size[0]), static_cast<LONG>(resource.size[1])};
    list_->RSSetViewports(1, &viewport);
    list_->RSSetScissorRects(1, &scissor);
    const D3D12_CLEAR_VALUE clear{.Format = desc.Format};
    const ComPtr<ID3D12Resource> texture = Create(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RENDER_TARGET, &clear);
    for (uint32_t layer = 0; layer < resource.Layers(); ++layer) {
      const D3D12_CPU_DESCRIPTOR_HANDLE view = Heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, false)->GetCPUDescriptorHandleForHeapStart();
      D3D12_RENDER_TARGET_VIEW_DESC target{.Format = desc.Format, .ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY};
      target.Texture2DMSArray = {layer, 1};
      device_->CreateRenderTargetView(texture.Get(), &target, view);
      list_->OMSetRenderTargets(1, &view, TRUE, nullptr);
      list_->SetGraphicsRoot32BitConstants(0, kSamples * 4, resource.words.data() + (static_cast<size_t>(layer) * kSamples * 4), 0);
      list_->DrawInstanced(3, 1, 0, 0);
    }
    Change(texture.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
    return texture;
  }

  void View(const Resource& resource, ID3D12Resource* made, ID3D12Resource* counter, D3D12_CPU_DESCRIPTOR_HANDLE view) {
    const auto count = static_cast<uint32_t>(resource.words.size());
    if (resource.Is("CBuffer")) {
      const D3D12_CONSTANT_BUFFER_VIEW_DESC desc{made->GetGPUVirtualAddress(), static_cast<UINT>(made->GetDesc().Width)};
      return device_->CreateConstantBufferView(&desc, view);
    }
    if (resource.IsBuffer()) {
      const bool raw = resource.Is("Raw");
      const bool structured = resource.Is("Structured");
      const DXGI_FORMAT format = raw ? DXGI_FORMAT_R32_TYPELESS : structured ? DXGI_FORMAT_UNKNOWN
                                                                             : FormatOf(resource);
      const uint32_t elements = raw ? count : structured ? count * 4 / resource.stride
                                                         : count / resource.components;
      const uint32_t stride = structured ? resource.stride : 0;
      if (resource.is_uav) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC desc{.Format = format, .ViewDimension = D3D12_UAV_DIMENSION_BUFFER};
        desc.Buffer = {0, elements, stride, 0, raw ? D3D12_BUFFER_UAV_FLAG_RAW : D3D12_BUFFER_UAV_FLAG_NONE};
        return device_->CreateUnorderedAccessView(made, counter, &desc, view);
      }
      D3D12_SHADER_RESOURCE_VIEW_DESC desc{.Format = format, .ViewDimension = D3D12_SRV_DIMENSION_BUFFER, .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
      desc.Buffer = {0, elements, stride, raw ? D3D12_BUFFER_SRV_FLAG_RAW : D3D12_BUFFER_SRV_FLAG_NONE};
      return device_->CreateShaderResourceView(made, &desc, view);
    }
    if (resource.is_uav) return device_->CreateUnorderedAccessView(made, nullptr, nullptr, view);
    if (!resource.Is("Cube") && (!resource.Is("Array") || resource.size[2] > 1)) return device_->CreateShaderResourceView(made, nullptr, view);
    D3D12_SHADER_RESOURCE_VIEW_DESC desc{.Format = FormatOf(resource), .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
    if (!resource.Is("Cube")) throw std::runtime_error("scene: an array has several layers");
    desc.ViewDimension = resource.Is("Array") ? D3D12_SRV_DIMENSION_TEXTURECUBEARRAY : D3D12_SRV_DIMENSION_TEXTURECUBE;
    if (resource.Is("Array")) {
      desc.TextureCubeArray = {0, 1, 0, resource.size[2] / 6, 0.0F};
    } else {
      desc.TextureCube = {0, 1, 0.0F};
    }
    device_->CreateShaderResourceView(made, &desc, view);
  }

  Copy Read(ID3D12Resource* resource, D3D12_RESOURCE_STATES state) {
    Change(resource, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const D3D12_RESOURCE_DESC desc = resource->GetDesc();
    Copy copy;
    uint64_t size = 0;
    device_->GetCopyableFootprints(&desc, 0, 1, 0, &copy.footprint, &copy.rows, &copy.row_size, &size);
    copy.buffer = Create(BufferDesc(size), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
      list_->CopyBufferRegion(copy.buffer.Get(), 0, resource, 0, size);
      return copy;
    }
    const D3D12_TEXTURE_COPY_LOCATION from{resource, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION to{copy.buffer.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    to.PlacedFootprint = copy.footprint;
    list_->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    return copy;
  }

  static std::vector<uint32_t> Words(const Copy& copy) {
    const size_t row = copy.row_size / 4;
    std::vector<uint32_t> words(row * copy.rows);
    const uint8_t* mapped = nullptr;
    CheckResult(copy.buffer->Map(0, nullptr, const_cast<void**>(reinterpret_cast<const void**>(&mapped))), "the result");
    for (size_t i = 0; i < copy.rows; ++i) std::memcpy(words.data() + (i * row), mapped + (i * copy.footprint.Footprint.RowPitch), copy.row_size);
    copy.buffer->Unmap(0, nullptr);
    return words;
  }

  /// @brief What the debug layer says since the last time. Clearing with another color than the best one is meant.
  std::string Messages() {
    std::string text;
    if (!messages_) return text;
    for (uint64_t i = 0; i < messages_->GetNumStoredMessages(); ++i) {
      size_t length = 0;
      messages_->GetMessage(i, nullptr, &length);
      std::vector<char> storage(length);
      auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
      messages_->GetMessage(i, message, &length);
      if (message->Severity > D3D12_MESSAGE_SEVERITY_WARNING || message->ID == D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE) continue;
      text += std::string(message->pDescription) + "\n";
    }
    messages_->ClearStoredMessages();
    return text;
  }

  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12InfoQueue> messages_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12Fence> fence_;
  ComPtr<ID3D12CommandAllocator> allocator_;
  ComPtr<ID3D12GraphicsCommandList> list_;
  ComPtr<ID3D12RootSignature> fill_root_;
  ComPtr<ID3D12PipelineState> fill_;
  std::vector<ComPtr<IUnknown>> keep_;  ///< Until the next draw.
  uint64_t done_ = 0;
};

}  // namespace parity
