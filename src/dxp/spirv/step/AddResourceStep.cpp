#include <dxp/spirv/step/AddResourceStep.hpp>

#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <expected>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "dxp/spirv/step/AddResourceStep_impl.hpp"
#include "dxp/StepConcept.hpp"

namespace dxp::spirv::step {
namespace {

using Index = AddResourceStep::Index;

struct Dimension {
  uint32_t dim = 0;
  uint32_t arrayed = 0;
  uint32_t coordinates = 0;
  dxp::ResourceDimension reported = dxp::ResourceDimension::Unknown;
};

Dimension DimensionOf(TextureKind kind) {
  switch (kind) {
    case TextureKind::Texture2D:
      return {.dim = SpvDim2D, .coordinates = 2, .reported = dxp::ResourceDimension::Texture2D};
    case TextureKind::Texture2DArray:
      return {.dim = SpvDim2D, .arrayed = 1, .coordinates = 3, .reported = dxp::ResourceDimension::Texture2DArray};
    case TextureKind::Texture3D:
      return {.dim = SpvDim3D, .coordinates = 3, .reported = dxp::ResourceDimension::Texture3D};
    case TextureKind::TextureCube:
      return {.dim = SpvDimCube, .coordinates = 3, .reported = dxp::ResourceDimension::TextureCube};
  }
  std::unreachable();
}

struct BuiltIn {
  std::string_view name;
  uint32_t number = 0;
  uint32_t model = 0;
  dxp::ComponentType type = dxp::ComponentType::Invalid;
  uint32_t width = 0;
};

/// @brief Those that need no capability and no other decoration.
constexpr BuiltIn kBuiltIns[] = {
    {.name = "FragCoord", .number = SpvBuiltInFragCoord, .model = SpvExecutionModelFragment, .type = dxp::ComponentType::F32, .width = 4},
    {.name = "FrontFacing", .number = SpvBuiltInFrontFacing, .model = SpvExecutionModelFragment, .type = dxp::ComponentType::I1, .width = 1},
    {.name = "VertexIndex", .number = SpvBuiltInVertexIndex, .model = SpvExecutionModelVertex, .type = dxp::ComponentType::I32, .width = 1},
    {.name = "InstanceIndex", .number = SpvBuiltInInstanceIndex, .model = SpvExecutionModelVertex, .type = dxp::ComponentType::I32, .width = 1},
    {.name = "WorkgroupId", .number = SpvBuiltInWorkgroupId, .model = SpvExecutionModelGLCompute, .type = dxp::ComponentType::U32, .width = 3},
    {.name = "LocalInvocationId", .number = SpvBuiltInLocalInvocationId, .model = SpvExecutionModelGLCompute, .type = dxp::ComponentType::U32, .width = 3},
    {.name = "GlobalInvocationId", .number = SpvBuiltInGlobalInvocationId, .model = SpvExecutionModelGLCompute, .type = dxp::ComponentType::U32, .width = 3},
};

const BuiltIn* FindBuiltIn(std::string_view name) {
  const auto* found = std::ranges::find(kBuiltIns, name, &BuiltIn::name);
  return found != std::end(kBuiltIns) ? found : nullptr;
}

uint32_t AddScalar(ShaderProgram& program, dxp::ComponentType type) {
  switch (type) {
    case dxp::ComponentType::I1:
      return program.AddType(SpvOpTypeBool, {});
    case dxp::ComponentType::I32:
      return program.AddType(SpvOpTypeInt, {32, 1});
    case dxp::ComponentType::U32:
      return program.AddType(SpvOpTypeInt, {32, 0});
    default:
      return program.AddType(SpvOpTypeFloat, {32});
  }
}

std::expected<uint32_t, std::string> ResolveIndex(const Index& index, const ExecutionContext& ctx) {
  if (const auto* number = std::get_if<uint32_t>(&index)) return *number;
  const std::string& name = std::get<std::string>(index);
  const auto* variable = ctx.FindVariable(name);
  if (variable == nullptr) return std::unexpected(std::format("the env variable '{}' isn't set", name));
  const double value = std::visit([](const auto& number) { return static_cast<double>(number); }, *variable);
  if (value < 0.0 || value >= std::numeric_limits<uint32_t>::max() || value != static_cast<uint32_t>(value)) {
    return std::unexpected(std::format("the env variable '{}' isn't a set or a binding", name));
  }
  return static_cast<uint32_t>(value);
}

/// @brief What the variables of a binding have to agree on.
std::pair<uint32_t, uint32_t> KindOf(const ShaderProgram& program, const Instruction& variable) {
  const Instruction* type = program.FindDescriptorType(variable);
  return {variable.operands[0], type != nullptr ? type->opcode : 0};
}

/// @brief One run of the step. Names and decorations are added for all of it at the end, in the order a module needs.
class Addition {
 public:
  explicit Addition(ExecutionContext& ctx) : ctx_(ctx), program_(ctx.program) {}

  std::expected<void, std::string> Add(const AddResourceStep::Texture& texture) {
    const auto place = FindPlace(texture, SpvStorageClassUniformConstant, SpvOpTypeImage);
    if (!place) return std::unexpected(place.error());
    const Dimension dimension = DimensionOf(texture.kind);
    const uint32_t scalar = AddScalar(program_, texture.element_type);
    const uint32_t type = program_.AddType(SpvOpTypeImage, {scalar, dimension.dim, 0, dimension.arrayed, 0, 1, SpvImageFormatUnknown});
    AddVariable(texture, *place, SpvStorageClassUniformConstant,
                {.binding_class = BindingClass::Texture, .type = type, .scalar = scalar, .coordinates = dimension.coordinates},
                {.dimension = dimension.reported, .element_type = texture.element_type, .vector_width = 4});
    return {};
  }

  std::expected<void, std::string> Add(const AddResourceStep::CBuffer& cbuffer) {
    const auto place = FindPlace(cbuffer, SpvStorageClassUniform, SpvOpTypeStruct);
    if (!place) return std::unexpected(place.error());
    std::vector<uint32_t> members;
    for (const dxp::CBufferField& field : cbuffer.layout.fields) members.push_back(program_.AddVectorType(AddScalar(program_, field.type), field.width));
    const uint32_t type = program_.AddGlobal(SpvOpTypeStruct, 0, std::move(members));
    names_.push_back({type, cbuffer.layout.type_name});
    decorations_.push_back({type, SpvDecorationBlock});
    for (uint32_t i = 0; i < cbuffer.layout.fields.size(); ++i) {
      names_.push_back({type, cbuffer.layout.fields[i].name, i});
      decorations_.push_back({type, SpvDecorationOffset, cbuffer.layout.fields[i].offset, i});
    }
    AddVariable(cbuffer, *place, SpvStorageClassUniform, {.binding_class = BindingClass::CBuffer, .type = type, .layout = cbuffer.layout}, {.cbuffer = cbuffer.layout});
    return {};
  }

  std::expected<void, std::string> Add(const AddResourceStep::Descriptor& sampler) {
    const auto place = FindPlace(sampler, SpvStorageClassUniformConstant, SpvOpTypeSampler);
    if (!place) return std::unexpected(place.error());
    AddVariable(sampler, *place, SpvStorageClassUniformConstant, {.binding_class = BindingClass::Sampler, .type = program_.AddType(SpvOpTypeSampler, {})}, {});
    return {};
  }

  std::expected<void, std::string> Add(const AddResourceStep::Input& input) {
    const BuiltIn& built_in = *FindBuiltIn(input.built_in);
    uint32_t existing = 0;
    for (const Instruction& instruction : program_.Instructions()) {
      if (instruction.opcode == SpvOpFunction) break;
      if (instruction.opcode == SpvOpEntryPoint && instruction.operands[0] != built_in.model) return std::unexpected(std::format("'{}' isn't an input of this shader stage", input.built_in));
      if (instruction.opcode != SpvOpVariable || instruction.operands[0] != SpvStorageClassInput) continue;
      // An entry point can't have two.
      if (program_.FindDecoration(instruction.id, SpvDecorationBuiltIn) == built_in.number) existing = instruction.id;
    }
    AddedResource resource{.binding_class = BindingClass::Input};
    if (existing != 0) {
      const uint32_t pointer = program_.FindDefinition(program_.TypeOf(existing));
      resource.variable = existing;
      if (pointer != kNone && program_.Instructions()[pointer].opcode == SpvOpTypePointer) resource.type = program_.Instructions()[pointer].operands[1];
      if (!program_.ShapeOf(resource.type)) return std::unexpected(std::format("the shader has '{}' with an unknown type", input.built_in));
    } else {
      const auto twice = std::ranges::find(inputs_, built_in.number, &std::pair<uint32_t, AddedResource>::first);
      if (twice != inputs_.end()) {
        resource = twice->second;
      } else {
        resource.type = program_.AddVectorType(AddScalar(program_, built_in.type), built_in.width);
        resource.variable = program_.AddGlobal(SpvOpVariable, program_.AddType(SpvOpTypePointer, {SpvStorageClassInput, resource.type}), {SpvStorageClassInput});
        names_.push_back({resource.variable, input.handle});
        decorations_.push_back({resource.variable, SpvDecorationBuiltIn, built_in.number});
        inputs_.emplace_back(built_in.number, resource);
      }
    }
    program_.AddToInterface(resource.variable);
    ctx_.resources[input.handle] = resource;
    ctx_.resource_bindings[input.handle] = {.handle = input.handle, .binding_class = BindingClass::Input};
    return {};
  }

  std::expected<void, std::string> Finish() {
    for (const Name& name : names_) program_.AddName(name.id, name.text, name.member);
    for (const Decoration& decoration : decorations_) {
      program_.AddDecoration(decoration.id, decoration.decoration, decoration.decoration == SpvDecorationBlock ? std::vector<uint32_t>{} : std::vector{decoration.operand}, decoration.member);
    }
    return program_.Commit();
  }

 private:
  struct Name {
    uint32_t id = 0;
    std::string text;
    uint32_t member = kNone;
  };

  struct Decoration {
    uint32_t id = 0;
    uint32_t decoration = 0;
    uint32_t operand = 0;
    uint32_t member = kNone;
  };

  struct Place {
    uint32_t set = 0;
    uint32_t binding = 0;
  };

  /// @brief Variables can share a binding, when it can be the same descriptor.
  std::expected<Place, std::string> FindPlace(const AddResourceStep::Descriptor& descriptor, uint32_t storage, uint32_t type) {
    const auto set = ResolveIndex(descriptor.set, ctx_);
    if (!set) return std::unexpected(set.error());
    const auto binding = ResolveIndex(*descriptor.binding, ctx_);
    if (!binding) return std::unexpected(binding.error());
    const auto fail = [&] { return std::unexpected(std::format("set {} binding {} is another kind of resource already", *set, *binding)); };
    for (const Instruction& instruction : program_.Instructions()) {
      if (instruction.opcode == SpvOpFunction) break;
      if (instruction.opcode != SpvOpVariable || program_.FindDecoration(instruction.id, SpvDecorationDescriptorSet) != *set || program_.FindDecoration(instruction.id, SpvDecorationBinding) != *binding) continue;
      if (KindOf(program_, instruction) != std::pair(storage, type)) return fail();
    }
    const auto [it, added] = places_.try_emplace({*set, *binding}, storage, type);
    if (!added && it->second != std::pair(storage, type)) return fail();
    return Place{.set = *set, .binding = *binding};
  }

  void AddVariable(const AddResourceStep::Descriptor& descriptor, const Place& place, uint32_t storage, AddedResource resource, dxp::ResourceTypeInfo type) {
    resource.variable = program_.AddGlobal(SpvOpVariable, program_.AddType(SpvOpTypePointer, {storage, resource.type}), {storage});
    names_.push_back({resource.variable, descriptor.handle});
    decorations_.push_back({resource.variable, SpvDecorationDescriptorSet, place.set});
    decorations_.push_back({resource.variable, SpvDecorationBinding, place.binding});
    // From SPIR-V 1.4 on an entry point lists all of its variables.
    if (ctx_.major_version > 1 || ctx_.minor_version >= 4) program_.AddToInterface(resource.variable);
    ctx_.resource_bindings[descriptor.handle] = {.handle = descriptor.handle,
                                                 .binding_class = resource.binding_class,
                                                 .register_index = place.binding,
                                                 .space = place.set,
                                                 .type = std::move(type),
                                                 .meta = descriptor.meta};
    ctx_.resources[descriptor.handle] = std::move(resource);
  }

  ExecutionContext& ctx_;
  ShaderProgram& program_;
  std::vector<Name> names_;
  std::vector<Decoration> decorations_;
  std::vector<std::pair<uint32_t, AddedResource>> inputs_;                         ///< Added by this step, by built-in.
  std::map<std::pair<uint32_t, uint32_t>, std::pair<uint32_t, uint32_t>> places_;  ///< The same, kinds by set and binding.
};

/// @brief All descriptors with their class and type.
template <typename Visit>
void ForEachDescriptor(const AddResourceStep& step, const Visit& visit) {
  for (const auto& texture : step.textures) {
    visit(texture, BindingClass::Texture, dxp::ResourceTypeInfo{.dimension = DimensionOf(texture.kind).reported, .element_type = texture.element_type, .vector_width = 4});
  }
  for (const auto& cbuffer : step.cbuffers) visit(cbuffer, BindingClass::CBuffer, dxp::ResourceTypeInfo{.cbuffer = cbuffer.layout});
  for (const auto& sampler : step.samplers) visit(sampler, BindingClass::Sampler, dxp::ResourceTypeInfo{});
}

}  // namespace

std::vector<dxp::ResourceDeclaration> Declarations(const AddResourceStep& step) {
  std::vector<dxp::ResourceDeclaration> declarations;
  const auto number = [](const Index& index) {
    const auto* value = std::get_if<uint32_t>(&index);
    return value != nullptr ? std::optional(*value) : std::nullopt;
  };
  ForEachDescriptor(step, [&](const AddResourceStep::Descriptor& descriptor, BindingClass binding_class, dxp::ResourceTypeInfo type) {
    declarations.push_back({.step = step.name,
                            .handle = descriptor.handle,
                            .binding_class = binding_class,
                            .register_index = descriptor.binding ? number(*descriptor.binding) : std::nullopt,
                            .space = number(descriptor.set),
                            .type = std::move(type),
                            .conditional = step.condition.has_value() || !step.required,
                            .meta = descriptor.meta});
  });
  return declarations;
}

std::expected<void, std::string> ResolveCBufferReferences(const AddResourceStep& step, dxp::detail::CBufferLayouts& layouts) {
  for (const auto& cbuffer : step.cbuffers) layouts[cbuffer.handle] = cbuffer.layout;
  return {};
}

std::expected<dxp::AddResourceResults, std::string> Execute(const AddResourceStep& step, ExecutionContext& ctx) {
  dxp::AddResourceResults results;
  Addition addition(ctx);
  const auto add_all = [&](const auto& declarations, uint32_t& count) -> std::expected<void, std::string> {
    for (const auto& declaration : declarations) {
      if (auto added = addition.Add(declaration); !added) {
        const std::string message = std::format("add_resource '{}': '{}': {}", step.name, declaration.handle, added.error());
        if (step.required) return std::unexpected(message);
        ctx.logger.Log(LogLevel::Warning, message + " — skipped (required: false)");
        continue;
      }
      ++count;
    }
    return {};
  };
  if (auto added = add_all(step.textures, results.textures_added); !added) return std::unexpected(added.error());
  if (auto added = add_all(step.cbuffers, results.cbuffers_added); !added) return std::unexpected(added.error());
  if (auto added = add_all(step.samplers, results.samplers_added); !added) return std::unexpected(added.error());
  if (auto added = add_all(step.inputs, results.inputs_added); !added) return std::unexpected(added.error());
  if (auto finished = addition.Finish(); !finished) return std::unexpected(std::format("add_resource '{}': {}", step.name, finished.error()));
  ctx.program_modified = true;
  ctx.state[step.name] = true;
  return results;
}

std::expected<void, std::string> Validate(const AddResourceStep& step, ValidationContext& ctx) {
  if (!ctx.names.insert(step.name).second) return std::unexpected("the name '" + step.name + "' is taken by another step");
  const auto add_handle = [&](const std::string& handle) -> std::expected<void, std::string> {
    if (handle.empty()) return std::unexpected("a resource needs a handle");
    if (!ctx.handles.insert(handle).second) return std::unexpected(std::format("the handle '{}' is taken", handle));
    return {};
  };
  std::expected<void, std::string> valid;
  ForEachDescriptor(step, [&](const AddResourceStep::Descriptor& descriptor, BindingClass, const dxp::ResourceTypeInfo&) {
    if (valid) valid = add_handle(descriptor.handle);
    if (valid && !descriptor.binding) valid = std::unexpected(std::format("'{}' needs a binding", descriptor.handle));
  });
  if (!valid) return valid;
  for (const auto& texture : step.textures) {
    if (texture.element_type != dxp::ComponentType::F32 && texture.element_type != dxp::ComponentType::U32 && texture.element_type != dxp::ComponentType::I32) {
      return std::unexpected(std::format("'{}': element_type must be F32, U32 or I32", texture.handle));
    }
  }
  for (const auto& cbuffer : step.cbuffers) {
    if (cbuffer.layout.fields.empty()) return std::unexpected(std::format("the cbuffer '{}' needs fields", cbuffer.handle));
  }
  for (const auto& input : step.inputs) {
    if (valid = add_handle(input.handle); !valid) return valid;
    if (FindBuiltIn(input.built_in) == nullptr) return std::unexpected(std::format("'{}': the built_in '{}' can't be added", input.handle, input.built_in));
  }
  if (step.textures.empty() && step.cbuffers.empty() && step.samplers.empty() && step.inputs.empty()) return std::unexpected("it adds nothing");
  return ValidateCondition<AddResourceStep::Results>(step.condition, ctx);
}

std::string DescribeOutcome(const AddResourceStep& /*step*/, const dxp::AddResourceResults& results, const ExecutionContext& /*ctx*/) {
  return std::format("added {} textures, {} cbuffers, {} samplers and {} inputs", results.textures_added, results.cbuffers_added, results.samplers_added, results.inputs_added);
}

auto AddResourceData::Compile() const -> std::expected<AddResourceStep, std::string> {
  AddResourceStep step;
  step.name = name;
  step.required = required;
  step.condition = condition.Compile();
  const auto descriptor = [](const auto& data) {
    return AddResourceStep::Descriptor{.handle = data.handle, .set = data.set, .binding = data.binding, .meta = dxp::detail::ToOptionalMetaValue(data.meta)};
  };
  for (const Texture& texture : textures) step.textures.push_back({descriptor(texture), texture.kind, texture.element_type});
  for (const CBuffer& cbuffer : cbuffers) {
    auto layout = dxp::detail::BuildCBufferLayout(cbuffer.handle, cbuffer.type, cbuffer.size, cbuffer.fields);
    if (!layout) return std::unexpected(std::format("add_resource '{}': {}", name, layout.error()));
    step.cbuffers.push_back({descriptor(cbuffer), std::move(*layout)});
  }
  for (const Sampler& sampler : samplers) step.samplers.push_back(descriptor(sampler));
  step.inputs = inputs;
  return step;
}

static_assert(RecipeStep<AddResourceStep>);
static_assert(ExecutableStep<AddResourceStep, ExecutionContext>);

}  // namespace dxp::spirv::step
