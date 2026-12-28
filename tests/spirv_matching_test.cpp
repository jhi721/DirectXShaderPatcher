// SPIR-V recipes: what patterns fit. Resources by their kind and name, inputs and outputs, what is reported about them, and
// how descriptors are counted.

#include <bitset>
#include <format>
#include <iostream>
#include <optional>

#include "tests/helper/SpirvRecipeHelper.hpp"

using namespace spirv_test;

namespace {

using dxp::BindingClass;
using dxp::InterpolationMode;
using dxp::ResourceDimension;
using dxp::ResourceReturnType;
using dxp::ResourceUsage;
using dxp::SignatureSemantic;

std::string Match(const std::string& match) { return Rule("      match: " + match + "\n"); }

/// @brief A read of a resource, by its instruction.
std::string Read(const std::string& op, const std::string& resource) { return "{opcode: " + op + ", operands: [{resource: {" + resource + "}}]}"; }

/// @brief A product with a number, by which the test modules tell their reads apart.
std::string Scaled(const std::string& value, int factor) { return "{opcode: FMul, operands: [" + value + ", {constant: " + std::to_string(factor) + "}]}"; }

ResourceUsage Usage(const std::string& match, const Bytes& module, const std::string& what, uint32_t matches = 1) {
  const RecipeReport report = Apply(Match(match), module, what, matches);
  const auto found = report.resource_usage.find("it");
  Check(found != report.resource_usage.end(), what + ": it is reported");
  return found != report.resource_usage.end() ? found->second : ResourceUsage{};
}

dxp::CheckResourceCountResults Count(const Bytes& module) {
  const auto report = Run("version: 1\nsteps: [{kind: check_resource_count, name: count}]\n", module);
  Check(report.has_value(), "descriptors are counted");
  return report ? std::get<dxp::CheckResourceCountResults>(report->steps.at(0).results) : dxp::CheckResourceCountResults{};
}

void CheckCount(const Bytes& module, int32_t textures, int32_t samplers, int32_t cbuffers, int32_t uavs, const std::string& what) {
  const auto count = Count(module);
  Check(count.textures == textures && count.samplers == samplers && count.cbuffers == cbuffers && count.uavs == uavs && count.total == textures + samplers + cbuffers + uavs && count.thread_groups == 0,
        std::format("{}: {} textures, {} samplers, {} cbuffers, {} uavs", what, count.textures, count.samplers, count.cbuffers, count.uavs));
}

// ── Resources ───────────────────────────────────────────────────────────────

/// @brief The same HLSL by DXC and by glslang.
void CheckHlslResources(const Bytes& module, const std::string& compiler, bool dxc) {
  const auto finds = [&](const std::string& match, uint32_t matches, const std::string& what) { Apply(Match(match), module, compiler + ": " + what, matches); };
  // Each kind is found by itself, and is the right one.
  const auto sampled = [&](const std::string& kind, int factor) {
    const std::string read = Read("ImageSampleImplicitLod", "resource_kind: " + kind);
    finds(read, 1, kind);
    finds(Scaled(read, factor), 1, kind + " is the right one");
  };
  sampled("Texture1D", 2);
  sampled("Texture2D", 3);
  sampled("Texture2DArray", 4);
  sampled("Texture3D", 6);
  sampled("TextureCube", 7);
  sampled("TextureCubeArray", 8);
  finds(Read("ImageSampleImplicitLod", "resource_kind: Texture2DMSArray"), 0, "a kind that isn't there");
  finds(Scaled(Read("ImageFetch", "resource_kind: Texture2DMS"), 5), 1, "Texture2DMS");
  finds(Scaled(Read("ImageFetch", "resource_kind: TypedBuffer"), 10), 1, "TypedBuffer");
  finds(Scaled(Read("ImageRead", "resource_kind: Texture2D"), 13), 1, "a storage image");
  finds(Read("ImageRead", "resource_kind: TypedBuffer, resource_class: UAV"), 1, "a storage texel buffer");
  finds(Read("ImageRead", "resource_class: SRV"), 0, "a storage image isn't an SRV");
  finds(Read("ImageWrite", "resource_class: UAV"), 2, "writes to images");
  finds(Read("ImageWrite", "resource_class: UAV, element_type: U32"), 1, "a write to an image of integers");
  // Element types.
  finds(Read("ImageFetch", "resource_kind: Texture2D, element_type: U32"), 1, "a texture of integers");
  finds(Read("ImageFetch", "element_type: F32"), 2, "textures of floats");
  finds(Read("ImageFetch", "element_type: I32"), 0, "signed integers are another type");
  // Classes, with and without a place.
  finds(Read("ImageSampleImplicitLod", "resource_class: SRV"), 6, "a class");
  finds(Read("ImageSampleImplicitLod", "resource_class: SRV, set: 1"), 6, "a class in a set");
  finds(Read("ImageSampleImplicitLod", "resource_class: SRV, set: 0"), 0, "a class in another set");
  finds(Scaled(Read("ImageSampleImplicitLod", "resource_class: SRV, binding: 5"), 7), 1, "a class at a binding");
  finds(Read("ImageSampleImplicitLod", "resource_class: UAV"), 0, "another class");
  // Buffers. DXC loads the four numbers of the raw buffer one by one, glslang as well.
  const std::string raw = "{opcode: Bitcast, operands: [{resource: {resource_kind: RawBuffer, resource_class: SRV, ";
  finds(Scaled(raw + "offset: [16, 20, 24, 28]}}]}", 11), 1, "a ByteAddressBuffer");
  finds(Scaled("{resource: {resource_kind: StructuredBuffer, resource_class: SRV}}", 12), 1, "a StructuredBuffer");
  finds(Scaled("{resource: {resource_kind: StructuredBuffer, stride: 32, resource_class: UAV}}", 16), 1, "a RWStructuredBuffer");
  finds("{opcode: FMul, operands: [{resource: {resource_kind: StructuredBuffer}}]}", 2, "structured buffers");
  finds("{opcode: FMul, operands: [{resource: {stride: 32, offset: [64, 68, 72, 76]}}]}", 1, "an element of a structured buffer");
  finds("{opcode: FMul, operands: [{resource: {stride: 16}}]}", 0, "another stride");
  finds("{opcode: FMul, operands: [{resource: {resource_class: CBuffer}}]}", 2, "values of a cbuffer");
  finds(Scaled("{resource: {resource_kind: CBuffer, offset: [24, 28]}}", 18), 1, "a value of a cbuffer");
  // Names, of the variable or of the block's type.
  finds(Scaled(Read("ImageSampleImplicitLod", "resource_name: volume"), 6), 1, "a name");
  finds(Read("ImageSampleImplicitLod", "resource_name: volum"), 0, "a part of a name");
  finds(Read("ImageSampleImplicitLod", "resource_name_like: volum"), 1, "a part of a name, by an expression");
  finds(Read("ImageSampleImplicitLod", "resource_name_like: '^(sky|skies)$'"), 2, "names by an expression");
  finds(Read("ImageSampleImplicitLod", "resource_name_like: '^ky'"), 0, "an expression that doesn't fit");
  finds("{opcode: FMul, operands: [{resource: {resource_name: Settings}}]}", 2, "the name of a cbuffer");
  if (dxc) finds("{opcode: FMul, operands: [{resource: {resource_name: type.StructuredBuffer.Item}}]}", 1, "the name of a buffer's type");
  // The sampler, whether the image or the sampler comes first in the instruction.
  finds(Read("ImageSampleImplicitLod", "resource_class: Sampler, set: 1, binding: 15"), 6, "a sampler that is put together with an image");
  finds(Read("ImageSampleImplicitLod", "resource_kind: Sampler, binding: 0"), 0, "the image's binding isn't the sampler's");
  finds(Read("ImageSampleImplicitLod", "resource_name: linear_clamp"), 0, "without the class it is the image");
  finds("{opcode: SampledImage, operands: [{resource: {resource_kind: Texture3D}}, {resource: {resource_class: Sampler}}]}", 1, "both parts of a SampledImage");
  finds(Read("ImageFetch", "resource_class: Sampler"), 0, "a fetch has no sampler");
  // Pointers: what is written.
  finds("{opcode: Store, operands: [{resource: {resource_class: UAV, resource_kind: RawBuffer, offset: 8}}]}", 1, "a write to a raw buffer");
  finds("{opcode: Store, operands: [{resource: {resource_class: UAV, stride: 32, offset: 112}}]}", 1, "a write to a structured buffer");
  finds("{opcode: Store, operands: [{resource: {resource_class: SRV}}]}", 0, "nothing writes an SRV");
  CheckCount(module, 11, 1, 1, 4, compiler);

  // What is reported.
  const auto usage = [&](const std::string& match, const std::string& what) { return Usage(match, module, compiler + ": " + what); };
  const auto is = [&](const ResourceUsage& it, BindingClass binding_class, uint32_t binding, std::optional<ResourceDimension> dimension, std::optional<ResourceReturnType> type, std::optional<uint32_t> stride, const std::string& what) {
    Check(it.binding_class == binding_class && it.register_index == binding && it.space == 1 && it.dimension == dimension && it.return_type == type && it.structure_stride == stride && !it.semantic && !it.interpolation && !it.built_in,
          compiler + ": the report of " + what);
  };
  is(usage("{opcode: ImageSampleImplicitLod, operands: [{resource: {resource_kind: Texture3D}, capture: it}]}", "Texture3D"), BindingClass::Texture, 4, ResourceDimension::Texture3D, ResourceReturnType::Float, {}, "Texture3D");
  is(usage("{opcode: ImageFetch, operands: [{resource: {resource_kind: Texture2D}, capture: it}]}", "Texture2D<uint4>"), BindingClass::Texture, 7, ResourceDimension::Texture2D, ResourceReturnType::UInt, {}, "Texture2D<uint4>");
  is(usage("{opcode: ImageFetch, operands: [{resource: {resource_kind: TypedBuffer}, capture: it}]}", "Buffer"), BindingClass::Texture, 8, ResourceDimension::Buffer, ResourceReturnType::Float, {}, "Buffer");
  is(usage("{opcode: ImageRead, operands: [{resource: {resource_kind: Texture2D}, capture: it}]}", "RWTexture2D"), BindingClass::Uav, 11, ResourceDimension::Texture2D, ResourceReturnType::Float, {}, "RWTexture2D");
  is(usage("{opcode: FMul, operands: [{resource: {resource_class: SRV, stride: 32}, capture: it}]}", "StructuredBuffer"), BindingClass::Texture, 10, ResourceDimension::StructuredBuffer, {}, 32, "StructuredBuffer");
  is(usage("{opcode: Store, operands: [{resource: {resource_kind: RawBuffer}, capture: it}]}", "RWByteAddressBuffer"), BindingClass::Uav, 13, ResourceDimension::RawBuffer, {}, {}, "RWByteAddressBuffer");
  is(usage("{opcode: SampledImage, operands: [{resource: {resource_kind: Texture3D}}, {resource: {resource_class: Sampler}, capture: it}]}", "SamplerState"), BindingClass::Sampler, 15, {}, {}, {}, "SamplerState");
  is(usage("{opcode: ImageSampleImplicitLod, operands: [{resource: {resource_class: Sampler}, capture: it}, {input: {components: x}}]}", "the sampler of a SampledImage"), BindingClass::Sampler, 15, {}, {}, {}, "the sampler of a SampledImage");
  const ResourceUsage gain = usage("{opcode: FMul, operands: [{resource: {resource_class: CBuffer, offset: [24, 28]}, capture: it}]}", "cbuffer");
  is(gain, BindingClass::CBuffer, 16, {}, {}, {}, "cbuffer");
  Check(gain.accessed_components == 0b1100, compiler + ": the components of a cbuffer's register");
}

/// @brief GLSL: images with samplers, and what D3D doesn't have.
void CheckGlslResources(const Bytes& module) {
  const auto finds = [&](const std::string& match, uint32_t matches, const std::string& what) { Apply(Match(match), module, "GLSL: " + what, matches); };
  finds(Scaled(Read("ImageSampleImplicitLod", "resource_kind: Texture2D"), 2), 1, "a combined image is a texture");
  finds(Scaled(Read("ImageSampleImplicitLod", "resource_kind: Sampler, binding: 0"), 2), 1, "a combined image is a sampler");
  finds(Read("ImageSampleImplicitLod", "resource_class: Sampler"), 2, "combined images are samplers");
  finds(Read("ImageSampleImplicitLod", "resource_class: SRV"), 2, "combined images are textures");
  finds(Read("ImageSampleImplicitLod", "resource_class: Sampler, resource_kind: Texture2DArray, element_type: I32"), 1, "a combined image is both at once");
  finds(Read("ImageFetch", "resource_kind: Texture2D"), 1, "a fetch of a combined image");
  finds(Read("ImageFetch", "resource_class: Sampler"), 0, "a fetch of a combined image has no sampler");
  finds(Scaled(Read("ImageFetch", "resource_kind: TypedBuffer, resource_class: SRV"), 6), 1, "a samplerBuffer");
  finds("{opcode: Image, operands: [{resource: {resource_class: Sampler}}]}", 1, "a samplerBuffer has no sampler");
  finds(Scaled(Read("ImageRead", "resource_class: UAV"), 7), 1, "a read-only image is still a UAV");
  finds(Scaled(Read("ImageRead", "resource_class: SRV"), 9), 1, "an input attachment can only be read");
  finds(Read("ImageRead", "resource_kind: Texture2D, set: 0, binding: 6"), 0, "an input attachment has no kind");
  finds(Scaled("{resource: {resource_class: SRV, resource_kind: StructuredBuffer, offset: [32, 36, 40, 44]}}", 8), 1, "a read-only buffer of several members");
  finds("{opcode: FMul, operands: [{resource: {resource_name: Lights}}]}", 1, "the block's name, when the variable has none");
  finds("{opcode: FMul, operands: [{resource: {resource_class: SRV, stride: 16}}]}", 0, "a buffer of several members has no stride");
  finds("{opcode: AtomicIAdd, operands: [{opcode: ImageTexelPointer, operands: [{resource: {resource_class: UAV, element_type: U32}}]}]}", 1, "an atomic");
  CheckCount(module, 6, 0, 0, 2, "GLSL");
  const ResourceUsage stored = Usage("{opcode: ImageRead, operands: [{resource: {resource_class: UAV}, capture: it}]}", module, "a storage image with a format");
  Check(stored.return_type == ResourceReturnType::SNorm && stored.dimension == ResourceDimension::Texture2D, "the return type of a storage image with a format");
  const ResourceUsage previous = Usage("{opcode: ImageRead, operands: [{resource: {resource_class: SRV}, capture: it}]}", module, "an input attachment");
  Check(previous.binding_class == BindingClass::Texture && !previous.dimension, "the report of an input attachment");
  const ResourceUsage lights = Usage("{opcode: FMul, operands: [{resource: {resource_class: SRV}, capture: it}]}", module, "a buffer of several members");
  Check(lights.binding_class == BindingClass::Texture && lights.dimension == ResourceDimension::StructuredBuffer && !lights.structure_stride, "the report of a buffer of several members");

  // Inputs with components, in a block, in a matrix and in an array.
  finds(Read("ImageSampleImplicitLod", "binding: 0, resource_class: SRV").insert(std::string("{opcode: ImageSampleImplicitLod, operands: [{resource: {binding: 0, resource_class: SRV}}").size(), ", {input: {location: 7, components: yz}}"), 1, "a location with another first component");
  finds("{opcode: ImageSampleImplicitLod, operands: [{}, {input: {location: 7, components: xy}}]}", 0, "components are the location's");
  finds(Scaled("{input: {location: 2}}", 10), 1, "a column of a matrix in a block");
  finds(Scaled("{input: {location: 3, components: zw}}", 11), 1, "a member of a block with a component");
  finds(Scaled("{input: {location: 9, components: xyz}}", 12), 1, "an element of an array");
  finds("{opcode: FMul, operands: [{input: {location: 8}}]}", 0, "another element of the array");
  finds("{opcode: Store, operands: [{output: {location: 2, components: w}}]}", 1, "one component of an output in an array");
  finds("{opcode: Store, operands: [{output: {location: 2, components: x}}]}", 0, "another component of it");
  finds("{opcode: Store, operands: [{output: {location: 1}}]}", 0, "another output of the array");
  finds("{opcode: Store, operands: [{output: {}}]}", 2, "all outputs");
}

/// @brief The bindings of the module with everything that patterns look at taken away.
void CheckWithoutNames(const std::string& text) {
  std::string stripped;
  for (size_t begin = 0; begin < text.size();) {
    const size_t end = text.find('\n', begin) + 1;
    const std::string line = text.substr(begin, end - begin);
    if (!line.contains("OpName ") && !line.contains("OpMemberName ")) stripped += line;
    begin = end;
  }
  const Bytes module = Assemble(stripped, SPV_ENV_UNIVERSAL_1_0);
  Apply(Match(Read("ImageSampleImplicitLod", "resource_name: volume")), module, "a name in a module without names", 0);
  Apply(Match(Read("ImageSampleImplicitLod", "resource_name_like: '.*'")), module, "any name in a module without names", 0);
  Apply(Match(Read("ImageSampleImplicitLod", "resource_kind: Texture3D")), module, "a kind in a module without names", 1);
}

/// @brief What old recipes leave out keeps its meaning.
void CheckDefaults() {
  const std::string globals = R"(%image = OpTypeImage %float 2D 0 0 0 1 Unknown
%volume_image = OpTypeImage %float 3D 0 0 0 1 Unknown
%sampled = OpTypeSampledImage %image
%sampled_volume = OpTypeSampledImage %volume_image
%image_pointer = OpTypePointer UniformConstant %sampled
%volume_pointer = OpTypePointer UniformConstant %sampled_volume
%first = OpVariable %image_pointer UniformConstant
%second = OpVariable %image_pointer UniformConstant
%third = OpVariable %volume_pointer UniformConstant
)";
  const std::string decorations = "OpDecorate %first DescriptorSet 0\nOpDecorate %first Binding 0\nOpDecorate %second DescriptorSet 0\nOpDecorate %second Binding 1\nOpDecorate %third DescriptorSet 1\nOpDecorate %third Binding 0\n";
  const auto body = [](const std::string& last) {
    return R"(%uv = OpVectorShuffle %vec2 %input %input 0 1
%uvw = OpVectorShuffle %vec3 %input %input 0 1 2
%i1 = OpLoad %sampled %first
%i2 = OpLoad %sampled %second
%i3 = OpLoad %sampled_volume %third
%s1 = OpImageSampleImplicitLod %vec4 %i1 %uv
%s2 = OpImageSampleImplicitLod %vec4 %i2 %uv
%s3 = OpImageSampleImplicitLod %vec4 %i3 %uvw
%a = OpFAdd %vec4 %s1 %s2
)" + last + "OpStore %out %b\n";
  };
  for (const spv_target_env version : kVersions) {
    const std::string interface = version == SPV_ENV_UNIVERSAL_1_0 ? "" : " %first %second %third";
    const Bytes module = Assemble(Added(body("%b = OpFAdd %vec4 %a %s3\n"), globals, decorations, interface), version);
    const Bytes wanted = Assemble(Added(body("%twice = OpFAdd %vec4 %s3 %s3\n%b = OpFAdd %vec4 %a %twice\n"), globals, decorations, interface), version);
    const auto finds = [&](const std::string& resource, uint32_t matches, const std::string& what) { Apply(Match(Read("ImageSampleImplicitLod", resource)), module, what, matches); };
    finds("", 1, "without anything it is set 0, binding 0");
    finds("binding: 1", 1, "without a set it is set 0");
    finds("set: 1", 1, "without a binding it is binding 0");
    finds("set: 1, binding: 1", 0, "nothing is there");
    finds("binding: 0", 1, "binding 0 of set 1 isn't meant");
    finds("resource_class: SRV", 3, "a kind is found anywhere");
    finds("resource_class: SRV, binding: 0", 2, "a kind at a binding of any set");
    finds("resource_class: SRV, set: 0", 2, "a kind at any binding of a set");
    // By the kind alone the right texture changes.
    CheckSame(Rule("      match: {opcode: ImageSampleImplicitLod, capture: texel, operands: [{resource: {resource_kind: Texture3D}}]}\n"
                   "      emit: [{opcode: FAdd, operands: [{capture: texel}, {capture: texel}], replace_captured: texel}]\n"),
              module, wanted, "a texture that is found by its kind");
    // What a recipe has added is found by its handle.
    const auto report = Run(Additions("    textures: [{handle: lut, set: 7, binding: 45, kind: Texture3D}]\n    samplers: [{handle: s, set: 7, binding: 46}]\n",
                                      kSum + "      emit: [{opcode: ImageSampleImplicitLod, operands: [{handle: lut}, {handle: s}, {capture: sum, components: xyz}], replace_captured: sum}]\n"
                                             "  - kind: apply_rule\n    name: again\n    rule:\n      match: {opcode: ImageSampleImplicitLod, operands: [{resource: {resource_name: lut}, capture: it}]}\n"),
                            module);
    Check(report && Matches(*report, 2) == 1 && report->resource_usage.at("it").register_index == 45, "an added texture by its handle");
  }
}

/// @brief DXVK makes every buffer an array of uints.
void CheckUintBuffer() {
  const std::string globals = R"(%uint = OpTypeInt 32 0
%words = OpTypeRuntimeArray %uint
%buffer_type = OpTypeStruct %words
%buffer_pointer = OpTypePointer Uniform %buffer_type
%word_pointer = OpTypePointer Uniform %uint
%buffer = OpVariable %buffer_pointer Uniform
)";
  const std::string body = "%pointer = OpAccessChain %word_pointer %buffer %n0 %n3\n%word = OpLoad %uint %pointer\n%number = OpBitcast %float %word\n%b = OpVectorTimesScalar %vec4 %color %number\nOpStore %out %b\n";
  const std::string decorations = "OpDecorate %words ArrayStride 4\nOpMemberDecorate %buffer_type 0 Offset 0\nOpDecorate %buffer_type BufferBlock\nOpDecorate %buffer DescriptorSet 0\nOpDecorate %buffer Binding 2\n";
  const auto checks = [](const Bytes& module, bool read_only, const std::string& what) {
    CheckValid(module, what);
    const std::string word = "{opcode: Bitcast, operands: [{capture: it, resource: {offset: 12, ";
    for (const std::string kind : {"RawBuffer", "StructuredBuffer"}) Apply(Match(word + "resource_kind: " + kind + "}}]}"), module, what + " as a " + kind);
    Apply(Match(word + "resource_class: SRV}}]}"), module, what + " as an SRV", read_only ? 1 : 0);
    Apply(Match(word + "resource_class: UAV}}]}"), module, what + " as a UAV", read_only ? 0 : 1);
    CheckCount(module, read_only ? 1 : 0, 0, 0, read_only ? 0 : 1, what);
    const ResourceUsage it = Usage(word + "resource_kind: RawBuffer}}]}", module, what);
    Check(it.binding_class == (read_only ? BindingClass::Texture : BindingClass::Uav) && it.dimension == ResourceDimension::RawBuffer && !it.structure_stride, what + ": the report");
  };
  checks(Assemble(Added(body, globals, decorations), SPV_ENV_UNIVERSAL_1_0), false, "a buffer");
  // DXVK decorates the variable, the compilers the members.
  checks(Assemble(Added(body, globals, decorations + "OpDecorate %buffer NonWritable\n"), SPV_ENV_UNIVERSAL_1_0), true, "a read-only variable");
  checks(Assemble(Added(body, globals, decorations + "OpMemberDecorate %buffer_type 0 NonWritable\n"), SPV_ENV_UNIVERSAL_1_0), true, "a read-only member");
  std::string storage = globals;
  for (size_t at = 0; (at = storage.find("Uniform", at)) != std::string::npos; at += 13) storage.replace(at, 7, "StorageBuffer");
  const std::string blocks = Replaced(decorations, "BufferBlock", "Block");
  checks(Assemble(Added(body, storage, blocks, " %buffer"), SPV_ENV_UNIVERSAL_1_6), false, "a storage buffer");
  checks(Assemble(Added(body, storage, blocks + "OpDecorate %buffer NonWritable\n", " %buffer"), SPV_ENV_UNIVERSAL_1_6), true, "a read-only storage buffer");
}

/// @brief What DXVK compiled: the samplers are one array, and the index into it comes from the host.
void CheckDxvk(const Bytes& module, const std::string& name, uint32_t location, int32_t cbuffers) {
  const auto finds = [&](const std::string& match, uint32_t matches, const std::string& what) { Apply(Match(match), module, name + ": " + what, matches); };
  const bool d3d9 = name == "dxvk2_1";
  finds(Read("ImageSampleImplicitLod", "resource_kind: Texture2D, element_type: F32"), 1, "the texture");
  finds(Read("ImageSampleImplicitLod", "resource_name_like: '^t0'"), 1, "the texture by its name");
  finds(Read("ImageSampleImplicitLod", "resource_class: Sampler"), 1, "the sampler");
  finds(Read("ImageSampleImplicitLod", "resource_class: Sampler, resource_name: sampler_heap, set: 0"), 1, "the sampler by the name of the array");
  finds(Read("ImageSampleImplicitLod", "resource_class: Sampler, set: 1"), 0, "the sampler isn't in the texture's set");
  if (!d3d9) {
    const ResourceUsage uv = Usage("{opcode: ImageSampleImplicitLod, operands: [{}, {input: {location: " + std::to_string(location) + ", components: xy}, capture: it}]}", module, name + ": the coordinate");
    Check(uv.binding_class == BindingClass::Input && uv.register_index == location && uv.interpolation == InterpolationMode::Linear && uv.accessed_components == 0b0011, name + ": the report of the coordinate");
  }
  const ResourceUsage sampler = Usage("{opcode: ImageSampleImplicitLod, operands: [{resource: {resource_class: Sampler}, capture: it}]}", module, name + ": the report of the sampler");
  Check(sampler.binding_class == BindingClass::Sampler && sampler.register_index == 0 && sampler.space == 0, name + ": the sampler's place");
  // DXVK 2 declares the texture twice, with and without a comparison.
  CheckCount(module, d3d9 ? 2 : 1, 1, cbuffers, 0, name);
}

// ── Inputs and outputs ──────────────────────────────────────────────────────

void CheckHlslInputs(const Bytes& module, const std::string& compiler) {
  const auto finds = [&](const std::string& match, uint32_t matches, const std::string& what) { Apply(Match(match), module, compiler + ": " + what, matches); };
  finds("{opcode: ImageSampleImplicitLod, operands: [{}, {input: {location: 1}}]}", 2, "an input by its location, not when a component is something else");
  finds("{opcode: ImageSampleImplicitLod, operands: [{}, {input: {location: 1, components: xy}}]}", 1, "two components");
  finds("{opcode: ImageSampleImplicitLod, operands: [{}, {input: {location: 1, components: yx}}]}", 0, "their order counts");
  finds("{opcode: ImageSampleImplicitLod, operands: [{}, {input: {location: 0, components: xyz}}]}", 2, "three components");
  finds("{opcode: ConvertFToS, operands: [{input: {built_in: FragCoord, components: xy}}]}", compiler == "DXC" ? 1 : 3, "a built-in");
  finds("{opcode: ConvertFToS, operands: [{input: {built_in: FrontFacing}}]}", 0, "another built-in");
  finds("{opcode: ConvertFToS, operands: [{output: {built_in: FragCoord}}]}", 0, "an input isn't an output");
  finds("{opcode: Select, operands: [{input: {built_in: FrontFacing}}]}", 1, "a bool");
  finds(Scaled("{input: {interp_mode: linear_centroid}}", 19), 1, "an interpolation");
  finds("{opcode: ImageSampleImplicitLod, operands: [{}, {input: {interp_mode: linear_noperspective, components: xy}}]}", 1, "another interpolation");
  finds("{opcode: Bitcast, operands: [{input: {interp_mode: constant}}]}", 1, "a flat input");
  finds("{opcode: Store, operands: [{output: {location: 0}}]}", 1, "a write to an output");
  finds("{opcode: Store, operands: [{output: {location: 0, components: xyzw}}]}", 1, "all of it");
  finds("{opcode: Store, operands: [{output: {location: 1}}]}", 0, "another output");
  finds("{opcode: Store, operands: [{input: {}}]}", 0, "nothing writes an input");

  const ResourceUsage uv = Usage("{opcode: ImageSampleImplicitLod, operands: [{}, {input: {location: 1, components: xy}, capture: it}]}", module, "uv");
  Check(uv.binding_class == BindingClass::Input && uv.register_index == 1 && uv.accessed_components == 0b0011 && uv.interpolation == InterpolationMode::LinearNoperspective && !uv.semantic && !uv.built_in && !uv.dimension, compiler + ": the report of an input");
  const ResourceUsage front = Usage("{opcode: Select, operands: [{input: {}, capture: it}]}", module, "front");
  Check(front.binding_class == BindingClass::Input && front.semantic == SignatureSemantic::IsFrontFace && front.built_in == "FrontFacing" && front.interpolation == InterpolationMode::Constant, compiler + ": the report of a built-in");
  const ResourceUsage id = Usage("{opcode: Bitcast, operands: [{input: {location: 3}, capture: it}]}", module, "id");
  Check(id.interpolation == InterpolationMode::Constant && id.accessed_components == 0b0001, compiler + ": the report of a flat input");
  const ResourceUsage color = Usage("{opcode: Store, operands: [{output: {location: 0}, capture: it}]}", module, "color");
  Check(color.binding_class == BindingClass::Output && color.register_index == 0 && color.accessed_components == 0b1111 && !color.interpolation, compiler + ": the report of an output");
}

void CheckVertexStages(const Bytes& vertex, const Bytes& geometry) {
  const auto finds = [&](const Bytes& module, const std::string& match, uint32_t matches, const std::string& what) { Apply(Match(match), module, what, matches); };
  finds(vertex, "{opcode: Store, operands: [{output: {built_in: Position}}]}", 2, "a member of gl_PerVertex");
  finds(vertex, "{opcode: Store, operands: [{output: {built_in: Position, components: xyzw}}]}", 1, "all of the position");
  finds(vertex, "{opcode: Store, operands: [{output: {built_in: Position, components: y}}]}", 2, "what writes its y");
  finds(vertex, "{opcode: Store, operands: [{output: {built_in: PointSize}}, " + Scaled("{opcode: ConvertSToF, operands: [{input: {built_in: VertexIndex}}]}", 3) + "]}", 1, "another member of gl_PerVertex");
  finds(vertex, Scaled("{input: {location: 2}}", 2), 1, "a vertex attribute");
  finds(vertex, Scaled("{opcode: FConvert, operands: [{input: {location: 3, components: z}}]}", 4), 1, "a double takes two components");
  finds(vertex, Scaled("{opcode: FConvert, operands: [{input: {location: 4, components: x}}]}", 5), 1, "the third double is in the next location");
  finds(vertex, "{opcode: FMul, operands: [{input: {interp_mode: linear}}]}", 0, "only a pixel shader's inputs are interpolated");
  const ResourceUsage position = Usage("{opcode: Store, operands: [{output: {built_in: Position, components: xyzw}, capture: it}]}", vertex, "position");
  Check(position.semantic == SignatureSemantic::Position && position.built_in == "Position" && position.accessed_components == 0b1111, "the report of a member of gl_PerVertex");
  const ResourceUsage size = Usage("{opcode: Store, operands: [{output: {built_in: PointSize}, capture: it}]}", vertex, "point size");
  Check(!size.semantic && size.built_in == "PointSize", "a built-in without a semantic");
  const ResourceUsage attribute = Usage(Scaled("{input: {location: 2}, capture: it}", 2), vertex, "attribute");
  Check(!attribute.interpolation && attribute.register_index == 2, "the report of a vertex attribute");

  // The vertex is no part of the location.
  finds(geometry, Scaled("{input: {built_in: Position}}", 2), 1, "a built-in of a vertex");
  finds(geometry, Scaled("{input: {location: 0, components: xyzw}}", 3), 1, "an input of a vertex with an index that isn't constant");
  finds(geometry, Scaled("{input: {location: 1, components: xy}}", 4), 1, "an input of a vertex");
  finds(geometry, "{opcode: FMul, operands: [{input: {location: 3}}]}", 0, "the third vertex isn't two locations further");
  finds(geometry, "{opcode: Store, operands: [{output: {location: 0, components: x}}]}", 2, "outputs have no vertex");
}

/// @brief Blocks with one location for all members, the second source of the blending, and reads in functions.
void CheckInterface() {
  const std::string globals = R"(%matrix = OpTypeMatrix %vec2 2
%inner = OpTypeStruct %vec2 %float %matrix
%block_type = OpTypeStruct %vec4 %inner %vec3
%block_pointer = OpTypePointer Input %block_type
%in_vec3 = OpTypePointer Input %vec3
%in_float = OpTypePointer Input %float
%block = OpVariable %block_pointer Input
%n7 = OpConstant %int 7
%list_type = OpTypeArray %vec4 %n7
%list_pointer = OpTypePointer Input %list_type
%list = OpVariable %list_pointer Input
%index_pointer = OpTypePointer Input %int
%index = OpVariable %index_pointer Input
%second = OpVariable %out_vec4 Output
)";
  const std::string body = R"(%p1 = OpAccessChain %in_vec3 %block %n2
%v1 = OpLoad %vec3 %p1
%m1 = OpVectorTimesScalar %vec3 %v1 %f2
%whole = OpLoad %block_type %block
%v2 = OpCompositeExtract %float %whole 1 1
%m2 = OpFMul %float %v2 %half
%i = OpLoad %int %index
%p3 = OpAccessChain %in_pointer %list %i
%v3 = OpLoad %vec4 %p3
%m3 = OpVectorTimesScalar %vec4 %v3 %tenth
%s1 = OpCompositeConstruct %vec4 %m1 %m2
%s2 = OpFAdd %vec4 %s1 %m3
OpStore %out %s2
OpStore %second %color
)";
  const std::string text = Added(body, globals, "OpDecorate %block_type Block\nOpDecorate %block Location 5\nOpDecorate %list Location 20\nOpDecorate %index Location 1\nOpDecorate %index Flat\nOpDecorate %second Location 0\nOpDecorate %second Index 1\nOpDecorate %out Index 0\n", " %block %list %index %second");
  for (const spv_target_env version : kVersions) {
    const Bytes module = Assemble(text, version);
    CheckValid(module, "a module with a block of inputs");
    const auto finds = [&](const std::string& match, uint32_t matches, const std::string& what) { Apply(Match(match), module, what, matches); };
    finds("{opcode: FMul, operands: [{input: {location: 10}}, {constant: 2}]}", 1, "members have the locations after the one before");
    finds("{opcode: FMul, operands: [{input: {location: 7, components: x}}, {constant: 0.5}]}", 1, "also members of members");
    finds("{opcode: FMul, operands: [{input: {location: 20}}]}", 0, "an element that isn't known has no location");
    finds("{opcode: FMul, operands: [{input: {}}, {constant: 0.1}]}", 1, "but it is an input");
    finds("{opcode: Store, operands: [{output: {location: 0}}]}", 1, "the second source of the blending isn't output 0");
    // Only what depends on an input changes: the sum of %in with itself, by the location.
    const std::string half = Replaced(body, "OpStore %second %color", "%other = OpVectorTimesScalar %vec4 %color %half\nOpStore %second %other");
    CheckSame(Rule("      match: {opcode: FAdd, capture: sum, operands: [{input: {location: 0}}, {input: {location: 0}}]}\n      emit: [{opcode: FMul, operands: [{capture: sum}, {constant: 0.5}], replace_captured: sum}]\n"),
              module, Assemble(Replaced(text, body, half), version), "a sum that is found by its input");
  }
  // What a function gets is the caller's.
  const std::string function = R"(%color_function = OpTypeFunction %vec4 %vec4
%read = OpFunction %vec4 None %color_function
%from = OpFunctionParameter %vec4
%read_entry = OpLabel
%scaled = OpVectorTimesScalar %vec4 %from %half
OpReturnValue %scaled
OpFunctionEnd
)";
  const Bytes called = Assemble(Module(Color("%result = OpFunctionCall %vec4 %read %input\nOpStore %out %result\n"), "", "%vec4", function), SPV_ENV_UNIVERSAL_1_0);
  CheckValid(called, "a module with a function");
  Apply(Match("{opcode: FMul, operands: [{input: {location: 0, components: xyzw}}]}"), called, "an input through a function's parameter");
  Apply(Match("{opcode: FMul, operands: [{input: {location: 1}}]}"), called, "another input through a function's parameter", 0);
}

// ── What is accessed ────────────────────────────────────────────────────────

/// @brief The same as in SM5's report: the swizzle or mask of the instruction's operand, as FXC writes it.
void CheckAccessed() {
  const std::string globals = R"(%uint = OpTypeInt 32 0
%uint2 = OpTypeVector %uint 2
%uint3 = OpTypeVector %uint 3
%int2 = OpTypeVector %int 2
%at = OpConstantComposite %int2 %n1 %n1
%uv = OpConstantComposite %vec2 %half %half
%u1 = OpConstant %uint 1
%image2 = OpTypeImage %float 2D 0 0 0 1 Unknown
%image2ms = OpTypeImage %float 2D 0 0 1 1 Unknown
%storage = OpTypeImage %uint 2D 0 0 0 2 R32ui
%sampler_type = OpTypeSampler
%both = OpTypeSampledImage %image2
%to_image2 = OpTypePointer UniformConstant %image2
%to_image2ms = OpTypePointer UniformConstant %image2ms
%to_storage = OpTypePointer UniformConstant %storage
%to_sampler = OpTypePointer UniformConstant %sampler_type
%to_both = OpTypePointer UniformConstant %both
%to_texel = OpTypePointer Image %uint
%texture = OpVariable %to_image2 UniformConstant
%textures_ms = OpVariable %to_image2ms UniformConstant
%target = OpVariable %to_storage UniformConstant
%samp = OpVariable %to_sampler UniformConstant
%combined = OpVariable %to_both UniformConstant
%double = OpTypeFloat 64
%item = OpTypeStruct %vec4 %vec3 %float %double %float
%items = OpTypeRuntimeArray %item
%buffer = OpTypeStruct %items
%to_buffer = OpTypePointer StorageBuffer %buffer
%to_item = OpTypePointer StorageBuffer %item
%to_vec4 = OpTypePointer StorageBuffer %vec4
%to_vec3 = OpTypePointer StorageBuffer %vec3
%to_number = OpTypePointer StorageBuffer %float
%to_double = OpTypePointer StorageBuffer %double
%list = OpVariable %to_buffer StorageBuffer
%words = OpTypeRuntimeArray %uint
%word_buffer = OpTypeStruct %words
%to_word_buffer = OpTypePointer StorageBuffer %word_buffer
%to_word = OpTypePointer StorageBuffer %uint
%raw = OpVariable %to_word_buffer StorageBuffer
%index_pointer = OpTypePointer Input %int
%index = OpVariable %index_pointer Input
%n4 = OpConstant %int 4
)";
  const std::string body = R"(%i = OpLoad %int %index
%image = OpLoad %image2 %texture
%image_ms = OpLoad %image2ms %textures_ms
%image_u = OpLoad %storage %target
%sampler = OpLoad %sampler_type %samp
%joined = OpSampledImage %both %image %sampler
%c1 = OpImageSampleImplicitLod %vec4 %joined %uv
%c2 = OpImageSampleDrefImplicitLod %float %joined %uv %half
%c3 = OpImageGather %vec4 %joined %uv %n1
%c4 = OpImageDrefGather %vec4 %joined %uv %half
%c5 = OpImageFetch %vec4 %image %at Lod %n0
%c6 = OpImageQuerySizeLod %int2 %image %n0
%c7 = OpImageQueryLevels %int %image
%c8 = OpImageQueryLod %vec2 %joined %uv
%c9 = OpImageQuerySamples %int %image_ms
%joined2 = OpLoad %both %combined
%c10 = OpImageSampleExplicitLod %vec4 %joined2 %uv Lod %f0
OpImageWrite %image_u %at %zero4u
%texel = OpImageTexelPointer %to_texel %target %at %u0
%c11 = OpAtomicIAdd %uint %texel %u1 %u0 %u1
%p1 = OpAccessChain %to_vec4 %list %n0 %n1 %n0
%v1 = OpLoad %vec4 %p1
%zw = OpVectorShuffle %vec2 %v1 %v1 1 3
%m1 = OpVectorTimesScalar %vec2 %zw %f2
%p2 = OpAccessChain %to_vec3 %list %n0 %i %n1
%v2 = OpLoad %vec3 %p2
%xz = OpVectorShuffle %vec2 %v2 %v2 0 2
%m2 = OpVectorTimesScalar %vec2 %xz %f2
%p3 = OpAccessChain %to_number %list %n0 %i %n2
%v3 = OpLoad %float %p3
%two = OpCompositeConstruct %vec2 %v3 %v3
%m3 = OpVectorTimesScalar %vec2 %two %half
%p4 = OpAccessChain %to_double %list %n0 %n1 %n3
%v4 = OpLoad %double %p4
%m4 = OpFConvert %float %v4
%p5 = OpAccessChain %to_number %list %n0 %n1 %n4
%whole = OpLoad %float %p5
%m5 = OpFMul %float %whole %tenth
%p6 = OpAccessChain %to_number %list %n0 %n1 %n1 %n2
%v6 = OpLoad %float %p6
%apart = OpCompositeConstruct %vec2 %m6base %v6
%m6 = OpVectorTimesScalar %vec2 %apart %tenth
OpStore %p2 %zero3
OpStore %p4 %d0
OpStore %p3 %f0
%pw = OpAccessChain %to_word %raw %n0 %i
%c12 = OpAtomicIAdd %uint %pw %u1 %u0 %u1
%length = OpArrayLength %uint %raw 0
OpStore %out %color
)";
  std::string text = Added(Replaced(Replaced(body, "%zero4u", "%u0000"), "%apart = OpCompositeConstruct %vec2 %m6base %v6", "%p7 = OpAccessChain %to_number %list %n0 %n1 %n1 %n0\n%v7 = OpLoad %float %p7\n%apart = OpCompositeConstruct %vec2 %v7 %v6"),
                           globals + "%u0 = OpConstant %uint 0\n%uint4 = OpTypeVector %uint 4\n%u0000 = OpConstantComposite %uint4 %u0 %u0 %u0 %u0\n%d0 = OpConstant %double 0\n",
                           "OpDecorate %index Location 1\nOpDecorate %index Flat\nOpDecorate %texture DescriptorSet 0\nOpDecorate %texture Binding 0\nOpDecorate %textures_ms DescriptorSet 0\nOpDecorate %textures_ms Binding 1\nOpDecorate %target DescriptorSet 0\nOpDecorate %target Binding 2\n"
                           "OpDecorate %samp DescriptorSet 0\nOpDecorate %samp Binding 3\nOpDecorate %combined DescriptorSet 0\nOpDecorate %combined Binding 4\nOpDecorate %list DescriptorSet 0\nOpDecorate %list Binding 5\nOpDecorate %raw DescriptorSet 0\nOpDecorate %raw Binding 6\n"
                           "OpDecorate %buffer Block\nOpDecorate %word_buffer Block\nOpMemberDecorate %buffer 0 Offset 0\nOpMemberDecorate %word_buffer 0 Offset 0\nOpDecorate %items ArrayStride 48\nOpDecorate %words ArrayStride 4\n"
                           "OpMemberDecorate %item 0 Offset 0\nOpMemberDecorate %item 1 Offset 16\nOpMemberDecorate %item 2 Offset 28\nOpMemberDecorate %item 3 Offset 32\nOpMemberDecorate %item 4 Offset 40\n",
                           " %index");
  text = WithCapability(WithCapability(text, "ImageQuery"), "Float64");
  const Bytes module = Assemble(text, SPV_ENV_UNIVERSAL_1_3);
  CheckValid(module, "a module with all kinds of accesses");
  const auto accesses = [&](const std::string& match, uint32_t components, const std::string& what, uint32_t matches = 1) {
    const ResourceUsage usage = Usage(match, module, what, matches);
    Check(usage.accessed_components == components, std::format("the accessed components of {}: {}, not {}", what, usage.accessed_components.to_string(), std::bitset<4>(components).to_string()));
  };
  const auto image = [&](const std::string& opcode, uint32_t components, const std::string& what) { accesses("{opcode: " + opcode + ", operands: [{resource: {resource_class: SRV}, capture: it}]}", components, what); };
  image("ImageSampleImplicitLod", 0b1111, "a sample");
  image("ImageSampleDrefImplicitLod", 0b0001, "a comparison");
  image("ImageGather", 0b1111, "a gather");
  image("ImageDrefGather", 0b1111, "a gather with a comparison");
  image("ImageFetch", 0b1111, "a fetch");
  image("ImageQuerySizeLod", 0b1111, "a size");
  image("ImageQueryLevels", 0b1111, "the levels");
  image("ImageQueryLod", 0b0011, "a level");
  image("ImageQuerySamples", 0b0001, "the samples");
  image("ImageSampleExplicitLod", 0b1111, "an image with its sampler");
  accesses("{opcode: ImageWrite, operands: [{resource: {resource_class: UAV}, capture: it}]}", 0b1111, "a write to an image");
  accesses("{opcode: ImageSampleDrefImplicitLod, operands: [{opcode: SampledImage, operands: [{capture: it}, {}]}]}", 0b0001, "an image, by what reads it with a sampler");
  accesses("{opcode: ImageSampleImplicitLod, operands: [{resource: {resource_class: Sampler}, capture: it}, {constant: 0.5}]}", 0, "a sampler");
  accesses("{opcode: AtomicIAdd, operands: [{opcode: ImageTexelPointer, operands: [{resource: {binding: 2}, capture: it}]}]}", 0, "an atomic on an image");
  accesses("{opcode: AtomicIAdd, operands: [{resource: {binding: 6}, capture: it}]}", 0, "an atomic on a buffer");
  accesses("{opcode: ArrayLength, operands: [{resource: {binding: 6}, capture: it}]}", 0b1111, "a buffer's length");
  accesses("{opcode: FMul, operands: [{resource: {binding: 5, offset: [52, 60]}, capture: it}]}", 0b0101, "two numbers of a vector: from the lowest one");
  accesses("{opcode: FMul, operands: [{resource: {binding: 5, offset: [64, 72]}, capture: it}]}", 0b0101, "two numbers that are loaded one by one");
  accesses("{opcode: FMul, operands: [{resource: {binding: 5, offset: 88}, capture: it}]}", 0b0001, "one number");
  accesses("{opcode: FMul, operands: [{resource: {binding: 5}, capture: it}, {constant: 2}]}", 0b0101, "numbers of an element that isn't known", 2);
  accesses("{opcode: FMul, operands: [{resource: {binding: 5}, capture: it}, {constant: 0.5}]}", 0b0001, "one number twice, of an element that isn't known");
  accesses("{opcode: FConvert, operands: [{resource: {binding: 5}, capture: it}]}", 0b0011, "a number of 64 bits");
  accesses("{opcode: Store, operands: [{resource: {binding: 5}, capture: it}, {constant: 0, capture: zero}]}", 0b0001, "a write of one number", 3);
  accesses("{opcode: Load, operands: [{resource: {binding: 5, offset: 80}, capture: it}]}", 0b0011, "a pointer to 64 bits");
  accesses("{opcode: Store, operands: [{resource: {binding: 5, offset: 80}, capture: it}]}", 0b0011, "a write of 64 bits");
}

/// @brief As FXC declares them.
void CheckBuiltIns() {
  struct BuiltIn {
    std::string name, type, decoration;
    std::optional<InterpolationMode> interpolation;
    std::string mode;
  };
  using enum InterpolationMode;
  const BuiltIn built_ins[] = {
      {"FragCoord", "vec4", "", LinearNoperspective, "linear_noperspective"},
      {"FragCoord", "vec4", "Sample", LinearNoperspectiveSample, "linear_noperspective_sample"},
      {"PrimitiveId", "int", "Flat", Constant, "constant"},
      {"Layer", "int", "Flat", Constant, "constant"},
      {"ViewportIndex", "int", "Flat", Constant, "constant"},
      {"SampleId", "int", "Flat", Constant, "constant"},
      {"ClipDistance", "distances", "", Linear, "linear"},
      {"CullDistance", "distances", "NoPerspective", LinearNoperspective, "linear_noperspective"},
      {"PointCoord", "vec2", "", {}, "linear"},
      {"SampleMask", "masks", "Flat", {}, "constant"},
  };
  for (const auto& [name, type, decoration, interpolation, mode] : built_ins) {
    const bool array = type == "distances" || type == "masks";
    const bool number = type == "int" || type == "masks";
    std::string body = array ? "%place = OpAccessChain %to_element %it %n0\n%read = OpLoad " + std::string(number ? "%int" : "%float") + " %place\n" : "%read = OpLoad %" + type + " %it\n";
    body += number ? "%used = OpConvertSToF %float %read\n" : "%used = OpFNegate %" + (array ? std::string("float") : type) + " %read\n";
    std::string text = Added(body + "OpStore %out %color\n", "%distances = OpTypeArray %float %n1\n%masks = OpTypeArray %int %n1\n%to_element = OpTypePointer Input " + std::string(number ? "%int" : "%float") + "\n%to_it = OpTypePointer Input %" + type + "\n%it = OpVariable %to_it Input\n",
                             "OpDecorate %it BuiltIn " + name + "\n" + (decoration.empty() ? "" : "OpDecorate %it " + decoration + "\n"), " %it");
    for (const char* capability : {"Geometry", "MultiViewport", "SampleRateShading", "ClipDistance", "CullDistance"}) text = WithCapability(text, capability);
    const Bytes module = Assemble(text, SPV_ENV_UNIVERSAL_1_0);
    CheckValid(module, name);
    const std::string opcode = number ? "ConvertSToF" : "FNegate";
    const ResourceUsage usage = Usage("{opcode: " + opcode + ", operands: [{input: {built_in: " + name + "}, capture: it}]}", module, name);
    Check(usage.interpolation == interpolation, "the interpolation of " + name + (decoration.empty() ? "" : ", " + decoration));
    Apply(Match("{opcode: " + opcode + ", operands: [{input: {built_in: " + name + ", interp_mode: " + mode + "}}]}"), module, name + " by its interpolation", interpolation ? 1 : 0);
  }
}

// ── Errors ──────────────────────────────────────────────────────────────────

void CheckErrors(const Bytes& module) {
  const auto error = [&](const std::string& operand, std::string_view message) { CheckError(Match("{opcode: FMul, operands: [{" + operand + "}]}"), module, message); };
  error("resource: {element_type: UNormF32}", "element_type must be F32, U32, I32, U64 or I64");
  error("resource: {element_type: F32, resource_kind: RawBuffer}", "only a texture or a TypedBuffer has an element_type");
  error("resource: {element_type: F32, resource_kind: Sampler}", "only a texture or a TypedBuffer has an element_type");
  error("resource: {stride: 4, resource_kind: RawBuffer}", "only a StructuredBuffer has a stride");
  error("resource: {resource_kind: TBuffer}", "resource_kind is one that SPIR-V recipes don't know");
  error("resource: {resource_class: Invalid}", "resource_class is SRV, UAV, CBuffer or Sampler");
  error("resource: {resource_name: ''}", "resource_name is empty");
  error("resource: {resource_name_like: '('}", "resource_name_like '(' isn't a regular expression");
  error("resource: {resource_name_like: ''}", "resource_name_like '' isn't a regular expression");
  error("input: {location: 0, built_in: FragCoord}", "an input or output has either a location or a built_in");
  error("input: {built_in: SV_Position}", "unknown built_in 'SV_Position' (names are the specification's, like FragCoord)");
  error("output: {built_in: Unknown}", "unknown built_in 'Unknown'");
  for (const std::string mode : {"undefined", "invalid"}) error("input: {interp_mode: " + mode + "}", "interp_mode is constant or one of the linear ones");
  error("input: {components: rgb}", "components are 1 to 4 of xyzw");
  error("input: {components: xyzwx}", "components are 1 to 4 of xyzw");
  for (const std::string more : {"output: {}", "constant: 1", "opcode: FAdd", "resource: {}"}) error("input: {}, " + more, "a pattern with an input or an output has nothing else to match");
  error("input: {}, operands: [{}]", "a pattern with an input or an output has nothing else to match");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: spirv_matching_test <folder of the test modules>\n";
    return 1;
  }
  const std::filesystem::path folder = argv[1];
  const std::string dxc = ReadText(folder / "resources_1.spvasm");
  const auto module = [&](const std::string& name, spv_target_env version = SPV_ENV_UNIVERSAL_1_0) { return Assemble(ReadText(folder / (name + ".spvasm")), version); };
  const Bytes hlsl = Assemble(dxc, SPV_ENV_UNIVERSAL_1_0);
  CheckHlslResources(hlsl, "DXC", true);
  CheckHlslResources(module("resources_4", SPV_ENV_UNIVERSAL_1_6), "DXC, SPIR-V 1.6", true);
  CheckHlslResources(module("resources_2"), "glslang", false);
  CheckGlslResources(module("resources_3"));
  CheckHlslInputs(hlsl, "DXC");
  CheckHlslInputs(module("resources_2"), "glslang");
  CheckVertexStages(module("interface_vert"), module("interface_geom"));
  CheckDxvk(module("dxvk2_1", SPV_ENV_UNIVERSAL_1_3), "dxvk2_1", 2, 3);
  CheckDxvk(module("dxvk3_1", SPV_ENV_UNIVERSAL_1_6), "dxvk3_1", 1, 0);
  CheckDxvk(module("dxvk3_2", SPV_ENV_UNIVERSAL_1_6), "dxvk3_2", 1, 1);
  CheckDxvk(module("dxvk3_3", SPV_ENV_UNIVERSAL_1_6), "dxvk3_3", 1, 1);
  CheckErrors(hlsl);
  CheckWithoutNames(dxc);
  CheckDefaults();
  CheckUintBuffer();
  CheckInterface();
  CheckAccessed();
  CheckBuiltIns();
  if (failures == 0) std::cout << "spirv_matching_test passed\n";
  return failures == 0 ? 0 : 1;
}