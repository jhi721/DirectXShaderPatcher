#include "dxp/spirv/step/common/Emit.hpp"

#include <spirv/unified1/GLSL.std.450.h>
#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <utility>

#include "dxp/spirv/InstructionInfo.hpp"
#include "dxp/spirv/step/common/Rule_impl.hpp"

namespace dxp::spirv::step::common {
namespace {

/// @brief What an instruction takes and makes, so that a rule can't make one the module can't have.
struct Signature {
  std::string_view op;
  /// @brief A letter per operand: `f` float, `i` integer, `u` unsigned integer, `b` bool, `*` any number. All but the
  /// first operand of Select have the same type.
  std::string_view operands;
  /// @brief `=` the operands' type, or a letter as above: then it has another one, of `type` unless it's bool.
  char result = '=';
};

constexpr Signature kSignatures[] = {
    {"FNegate", "f"},
    {"FAdd", "ff"},
    {"FSub", "ff"},
    {"FMul", "ff"},
    {"FDiv", "ff"},
    {"FRem", "ff"},
    {"FMod", "ff"},
    {"Dot", "ff"},
    {"SNegate", "i"},
    {"IAdd", "ii"},
    {"ISub", "ii"},
    {"IMul", "ii"},
    {"UDiv", "uu"},
    {"SDiv", "ii"},
    {"UMod", "uu"},
    {"SRem", "ii"},
    {"SMod", "ii"},
    {"ShiftRightLogical", "ii"},
    {"ShiftRightArithmetic", "ii"},
    {"ShiftLeftLogical", "ii"},
    {"BitwiseOr", "ii"},
    {"BitwiseXor", "ii"},
    {"BitwiseAnd", "ii"},
    {"Not", "i"},
    {"LogicalEqual", "bb"},
    {"LogicalNotEqual", "bb"},
    {"LogicalOr", "bb"},
    {"LogicalAnd", "bb"},
    {"LogicalNot", "b"},
    {"Select", "b**"},
    {"IsNan", "f", 'b'},
    {"IsInf", "f", 'b'},
    {"IEqual", "ii", 'b'},
    {"INotEqual", "ii", 'b'},
    {"UGreaterThan", "ii", 'b'},
    {"SGreaterThan", "ii", 'b'},
    {"UGreaterThanEqual", "ii", 'b'},
    {"SGreaterThanEqual", "ii", 'b'},
    {"ULessThan", "ii", 'b'},
    {"SLessThan", "ii", 'b'},
    {"ULessThanEqual", "ii", 'b'},
    {"SLessThanEqual", "ii", 'b'},
    {"FOrdEqual", "ff", 'b'},
    {"FUnordEqual", "ff", 'b'},
    {"FOrdNotEqual", "ff", 'b'},
    {"FUnordNotEqual", "ff", 'b'},
    {"FOrdLessThan", "ff", 'b'},
    {"FUnordLessThan", "ff", 'b'},
    {"FOrdGreaterThan", "ff", 'b'},
    {"FUnordGreaterThan", "ff", 'b'},
    {"FOrdLessThanEqual", "ff", 'b'},
    {"FUnordLessThanEqual", "ff", 'b'},
    {"FOrdGreaterThanEqual", "ff", 'b'},
    {"FUnordGreaterThanEqual", "ff", 'b'},
    {"ConvertFToU", "f", 'u'},
    {"ConvertFToS", "f", 'i'},
    {"ConvertSToF", "i", 'f'},
    {"ConvertUToF", "i", 'f'},
    {"Bitcast", "*", '*'},
    {"GLSL.Round", "f"},
    {"GLSL.RoundEven", "f"},
    {"GLSL.Trunc", "f"},
    {"GLSL.FAbs", "f"},
    {"GLSL.SAbs", "i"},
    {"GLSL.FSign", "f"},
    {"GLSL.SSign", "i"},
    {"GLSL.Floor", "f"},
    {"GLSL.Ceil", "f"},
    {"GLSL.Fract", "f"},
    {"GLSL.Radians", "f"},
    {"GLSL.Degrees", "f"},
    {"GLSL.Sin", "f"},
    {"GLSL.Cos", "f"},
    {"GLSL.Tan", "f"},
    {"GLSL.Asin", "f"},
    {"GLSL.Acos", "f"},
    {"GLSL.Atan", "f"},
    {"GLSL.Sinh", "f"},
    {"GLSL.Cosh", "f"},
    {"GLSL.Tanh", "f"},
    {"GLSL.Atan2", "ff"},
    {"GLSL.Pow", "ff"},
    {"GLSL.Exp", "f"},
    {"GLSL.Log", "f"},
    {"GLSL.Exp2", "f"},
    {"GLSL.Log2", "f"},
    {"GLSL.Sqrt", "f"},
    {"GLSL.InverseSqrt", "f"},
    {"GLSL.FMin", "ff"},
    {"GLSL.UMin", "ii"},
    {"GLSL.SMin", "ii"},
    {"GLSL.FMax", "ff"},
    {"GLSL.UMax", "ii"},
    {"GLSL.SMax", "ii"},
    {"GLSL.FClamp", "fff"},
    {"GLSL.UClamp", "iii"},
    {"GLSL.SClamp", "iii"},
    {"GLSL.FMix", "fff"},
    {"GLSL.Step", "ff"},
    {"GLSL.SmoothStep", "fff"},
    {"GLSL.Fma", "fff"},
    {"GLSL.NMin", "ff"},
    {"GLSL.NMax", "ff"},
    {"GLSL.NClamp", "fff"},
};

/// @brief Reads of an added texture: the texture, for a sample the sampler, the coordinate and, unless it's implicit, the mip.
struct ImageRead {
  std::string_view op;
  size_t operands = 0;
  bool samples = false;
};

constexpr ImageRead kImageReads[] = {
    {.op = "ImageSampleImplicitLod", .operands = 3, .samples = true},
    {.op = "ImageSampleExplicitLod", .operands = 4, .samples = true},
    {.op = "ImageFetch", .operands = 3},
};

/// @brief Instructions that do something besides making a value. Those without one can only be an entry of `emit`.
struct Effect {
  std::string_view op;
  size_t operands = 0;
  bool has_value = false;
  std::expected<EmittedValue, std::string> (*make)(const EmitValue& value, const EmitContext& ctx) = nullptr;
};

constexpr Effect kEffects[] = {
    {.op = "Nop", .make = [](const EmitValue&, const EmitContext& ctx) -> std::expected<EmittedValue, std::string> {
       ctx.program.Insert(ctx.before, SpvOpNop, 0, {}, ctx.owner);
       return EmittedValue{};
     }},
};

constexpr std::string_view kConstruct = "CompositeConstruct";

const Effect* FindEffect(std::string_view op) {
  const auto* found = std::ranges::find(kEffects, op, &Effect::op);
  return found != std::end(kEffects) ? found : nullptr;
}

const ImageRead* FindImageRead(std::string_view op) {
  const auto* found = std::ranges::find(kImageReads, op, &ImageRead::op);
  return found != std::end(kImageReads) ? found : nullptr;
}

const Signature* FindSignature(std::string_view op) {
  const auto* found = std::ranges::find(kSignatures, op, &Signature::op);
  return found != std::end(kSignatures) ? found : nullptr;
}

bool IsOfKind(ComponentType type, char kind) {
  switch (type) {
    case ComponentType::F16:
    case ComponentType::F32:
    case ComponentType::F64:
      return kind == 'f' || kind == '*';
    case ComponentType::U8:
    case ComponentType::U16:
    case ComponentType::U32:
    case ComponentType::U64:
      return kind == 'u' || kind == 'i' || kind == '*';
    case ComponentType::I8:
    case ComponentType::I16:
    case ComponentType::I32:
    case ComponentType::I64:
      return kind == 'i' || kind == '*';
    case ComponentType::I1:
      return kind == 'b';
    default:
      return false;
  }
}

uint32_t BitsOf(ComponentType type) {
  switch (type) {
    case ComponentType::I8:
    case ComponentType::U8:
      return 8;
    case ComponentType::I16:
    case ComponentType::U16:
    case ComponentType::F16:
      return 16;
    case ComponentType::I64:
    case ComponentType::U64:
    case ComponentType::F64:
      return 64;
    default:
      return 32;
  }
}

/// @brief The id of a scalar type. Only 32 bit ones and bool can be added: the others need a capability.
std::expected<uint32_t, std::string> FindOrAddType(ShaderProgram& program, ComponentType type) {
  for (const Instruction& instruction : program.Instructions()) {
    if (instruction.opcode == SpvOpFunction) break;
    if (instruction.id != 0 && program.ScalarType(instruction.id) == type) return instruction.id;
  }
  switch (type) {
    case ComponentType::I1:
      return program.AddType(SpvOpTypeBool, {});
    case ComponentType::I32:
      return program.AddType(SpvOpTypeInt, {32, 1});
    case ComponentType::U32:
      return program.AddType(SpvOpTypeInt, {32, 0});
    case ComponentType::F32:
      return program.AddType(SpvOpTypeFloat, {32});
    default:
      return std::unexpected("the module doesn't have the type");
  }
}

/// @brief 64 bit floats have no transcendental functions.
bool HasNoDoubles(uint32_t opcode) {
  return opcode >= (kGlsl | GLSLstd450Radians) && opcode <= (kGlsl | GLSLstd450Log2);
}

EmittedValue MakeConstant(ShaderProgram& program, const std::vector<double>& numbers, uint32_t scalar) {
  EmittedValue value{.components = {}, .scalar = scalar, .constant = true};
  for (const double number : numbers) value.components.push_back({program.AddConstant(scalar, number)});
  return value;
}

EmitValue MakeOp(std::string op, std::vector<EmitValue> operands) {
  EmitValue value;
  value.op = std::move(op);
  value.operands = std::move(operands);
  return value;
}

EmitValue MakeNumber(double number) {
  EmitValue value;
  value.constant = number;
  return value;
}

/// @brief A constant that gets the type of what it is used with.
bool IsUntyped(const EmitValue& value) { return value.constant && !value.type; }

std::expected<EmittedValue, std::string> Emit(const EmitValue& value, const EmitContext& ctx);

/// @brief The value, or a constant of this type.
std::expected<EmittedValue, std::string> EmitAs(const EmitValue& value, uint32_t scalar, const EmitContext& ctx) {
  if (!IsUntyped(value)) return Emit(value, ctx);
  const auto numbers = ResolveConstant(*value.constant, ctx.execution.variables);
  if (!numbers) return std::unexpected(numbers.error());
  return MakeConstant(ctx.program, *numbers, scalar);
}

std::expected<const AddedResource*, std::string> FindAdded(const std::string& handle, const EmitContext& ctx) {
  const auto found = ctx.execution.resources.find(handle);
  if (found == ctx.execution.resources.end()) return std::unexpected(std::format("'{}' wasn't added, its step didn't run", handle));
  return &found->second;
}

/// @brief The numbers of an input, or of a cbuffer's field.
std::expected<EmittedValue, std::string> EmitResource(const EmitValue& value, const EmitContext& ctx) {
  const auto resource = FindAdded(value.resource, ctx);
  if (!resource) return std::unexpected(resource.error());
  ShaderProgram& program = ctx.program;
  const auto load = [&](uint32_t type, uint32_t pointer) {
    const uint32_t id = program.Insert(ctx.before, SpvOpLoad, type, {pointer}, ctx.owner);
    return EmittedValue{.components = program.ComponentsOf(id), .scalar = program.ShapeOf(type)->scalar};
  };
  if ((*resource)->binding_class == BindingClass::Input && value.field.empty()) {
    if ((*resource)->path.empty()) return load((*resource)->type, (*resource)->variable);
    std::vector<uint32_t> operands = {(*resource)->variable};
    for (const uint32_t index : (*resource)->path) operands.push_back(program.AddConstant(program.AddType(SpvOpTypeInt, {32, 0}), index));
    return load((*resource)->type, program.Insert(ctx.before, SpvOpAccessChain, program.AddType(SpvOpTypePointer, {(*resource)->storage, (*resource)->type}), std::move(operands), ctx.owner));
  }
  if ((*resource)->binding_class != BindingClass::CBuffer) return std::unexpected(std::format("'{}' has no value of its own", value.resource));
  const std::vector<dxp::CBufferField>& fields = (*resource)->layout.fields;
  const auto field = std::ranges::find(fields, value.field, &dxp::CBufferField::name);
  if (field == fields.end()) return std::unexpected(std::format("'{}' has no field '{}'", value.resource, value.field));
  const uint32_t member = static_cast<uint32_t>(field - fields.begin());
  const std::array path = {member};
  const uint32_t type = program.TypeAt((*resource)->type, path);
  const uint32_t pointer = program.AddType(SpvOpTypePointer, {SpvStorageClassUniform, type});
  const uint32_t index = program.AddConstant(program.AddType(SpvOpTypeInt, {32, 0}), member);
  return load(type, program.Insert(ctx.before, SpvOpAccessChain, pointer, {(*resource)->variable, index}, ctx.owner));
}

std::expected<EmittedValue, std::string> EmitImageRead(const EmitValue& value, const ImageRead& read, const EmitContext& ctx) {
  ShaderProgram& program = ctx.program;
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.op, reason)); };
  const auto load = [&](size_t operand, BindingClass wanted) -> std::expected<const AddedResource*, std::string> {
    const EmitValue& handle = value.operands[operand];
    if (handle.resource.empty()) return fail(std::format("operand {} isn't a resource", operand));
    const auto resource = FindAdded(handle.resource, ctx);
    if (!resource) return fail(resource.error());
    if ((*resource)->binding_class != wanted) return fail(std::format("'{}' isn't a {}", handle.resource, wanted == BindingClass::Texture ? "texture" : "sampler"));
    return *resource;
  };
  const auto texture = load(0, BindingClass::Texture);
  if (!texture) return std::unexpected(texture.error());
  const dxp::sm6::ResourceKind kind = *(*texture)->kind;
  if (kind == dxp::sm6::ResourceKind::Texture2DMS || kind == dxp::sm6::ResourceKind::Texture2DMSArray || kind == dxp::sm6::ResourceKind::TypedBuffer) return fail(std::format("'{}' has no levels of detail", value.operands[0].resource));
  const bool explicit_lod = value.operands.size() == (read.samples ? 4U : 3U);
  if (read.samples && !explicit_lod && !program.IsPixelShader()) return fail("only a pixel shader has an implicit level of detail");
  if (read.samples && program.ScalarType((*texture)->scalar) != ComponentType::F32) return fail("a texture of integers can't be sampled");

  const uint32_t number = program.AddType(read.samples ? SpvOpTypeFloat : SpvOpTypeInt, read.samples ? std::vector{32U} : std::vector{32U, 1U});
  const auto coordinate = [&](size_t operand, uint32_t width) -> std::expected<uint32_t, std::string> {
    const auto emitted = EmitAs(value.operands[operand], number, ctx);
    if (!emitted) return std::unexpected(emitted.error());
    const ComponentType type = program.ScalarType(emitted->scalar);
    if (read.samples ? type != ComponentType::F32 : type != ComponentType::I32 && type != ComponentType::U32) return fail(std::format("operand {} has the wrong type", operand));
    if (emitted->components.size() != width && (!emitted->constant || emitted->components.size() != 1)) return fail(std::format("operand {} has {} components, not {}", operand, emitted->components.size(), width));
    return ComposeValue(*emitted, width, ctx);
  };
  const size_t first = read.samples ? 2 : 1;
  const auto at = coordinate(first, (*texture)->coordinates);
  if (!at) return std::unexpected(at.error());
  uint32_t image = program.Insert(ctx.before, SpvOpLoad, (*texture)->type, {(*texture)->variable}, ctx.owner);
  if (read.samples) {
    const auto sampler = load(1, BindingClass::Sampler);
    if (!sampler) return std::unexpected(sampler.error());
    const uint32_t loaded = program.Insert(ctx.before, SpvOpLoad, (*sampler)->type, {(*sampler)->variable}, ctx.owner);
    image = program.Insert(ctx.before, SpvOpSampledImage, program.AddType(SpvOpTypeSampledImage, {(*texture)->type}), {image, loaded}, ctx.owner);
  }
  std::vector<uint32_t> operands = {image, *at};
  if (explicit_lod) {
    const auto lod = coordinate(first + 1, 1);
    if (!lod) return std::unexpected(lod.error());
    operands.insert(operands.end(), {SpvImageOperandsLodMask, *lod});
  }
  const uint32_t id = program.Insert(ctx.before, FindInstructionInfo(value.op)->opcode, program.AddVectorType((*texture)->scalar, 4), std::move(operands), ctx.owner);
  return EmittedValue{.components = program.ComponentsOf(id), .scalar = (*texture)->scalar};
}

/// @brief One vector of all components. It is only made where it's used.
std::expected<EmittedValue, std::string> EmitConstruct(const EmitValue& value, const EmitContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.op, reason)); };
  std::vector<std::optional<EmittedValue>> parts(value.operands.size());
  uint32_t scalar = 0;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (IsUntyped(value.operands[i])) continue;
    auto part = Emit(value.operands[i], ctx);
    if (!part) return part;
    if (scalar == 0) scalar = part->scalar;
    if (part->scalar != scalar) return fail("its operands have different types");
    parts[i] = std::move(*part);
  }
  if (scalar == 0) return fail("all of its operands are constants, give one a type");
  EmittedValue vector{.scalar = scalar, .constant = true};
  for (size_t i = 0; i < parts.size(); ++i) {
    if (!parts[i]) {
      auto part = EmitAs(value.operands[i], scalar, ctx);
      if (!part) return fail(part.error());
      parts[i] = std::move(*part);
    }
    vector.constant &= parts[i]->constant;
    vector.components.insert(vector.components.end(), parts[i]->components.begin(), parts[i]->components.end());
  }
  if (vector.components.size() > 4) return fail("a value has more than 4 components");
  return vector;
}

/// @brief Puts constants that a call passes without a type where the function uses them, as they get their type there.
void PassConstants(EmitValue& value, const std::map<std::string, const EmitValue*>& constants) {
  for (EmitValue& operand : value.operands) PassConstants(operand, constants);
  const auto constant = value.capture.empty() ? constants.end() : constants.find(value.capture);
  if (constant != constants.end()) value = *constant->second;
}

std::expected<EmittedValue, std::string> EmitFunction(const EmitValue& value, const EmitContext& ctx) {
  const auto found = ctx.execution.functions.find(value.function);
  if (found == ctx.execution.functions.end()) return std::unexpected(std::format("the function '{}' wasn't declared, its step didn't run", value.function));
  const DeclareFunctionStep& function = *found->second;
  std::map<std::string, const EmitValue*> constants;
  std::map<std::string, EmittedValue> values;
  for (size_t i = 0; i < value.operands.size(); ++i) {
    if (IsUntyped(value.operands[i])) {
      constants.emplace(function.params[i], &value.operands[i]);
      continue;
    }
    auto argument = Emit(value.operands[i], ctx);
    if (!argument) return argument;
    values.emplace(function.params[i], std::move(*argument));
  }
  EmitContext body = ctx;
  // Validation has checked the names.
  body.resolve = [&](const std::string& name) -> std::expected<EmittedValue, std::string> { return values.at(name); };
  const auto emit = [&](EmitValue inner) -> std::expected<EmittedValue, std::string> {
    PassConstants(inner, constants);
    auto emitted = Emit(inner, body);
    if (!emitted) return std::unexpected(std::format("in '{}': {}", function.name, emitted.error()));
    return emitted;
  };
  for (const EmitPattern& pattern : function.emit) {
    auto emitted = emit(pattern);
    if (!emitted) return emitted;
    if (!pattern.name.empty()) values.emplace(pattern.name, std::move(*emitted));
  }
  return IsEmpty(function.result) ? EmittedValue{} : emit(function.result);
}

std::expected<EmittedValue, std::string> EmitOp(const EmitValue& value, const EmitContext& ctx) {
  // As D3D's: NaN becomes 0.
  if (value.op == "saturate") return EmitOp(MakeOp("GLSL.NClamp", {value.operands[0], MakeNumber(0.0), MakeNumber(1.0)}), ctx);
  if (value.op == "mad") return EmitOp(MakeOp("FAdd", {MakeOp("FMul", {value.operands[0], value.operands[1]}), value.operands[2]}), ctx);

  if (value.op == kConstruct) return EmitConstruct(value, ctx);
  if (const ImageRead* read = FindImageRead(value.op)) return EmitImageRead(value, *read, ctx);
  if (const Effect* effect = FindEffect(value.op)) return effect->make(value, ctx);

  ShaderProgram& program = ctx.program;
  const Signature& signature = *FindSignature(value.op);
  const uint32_t opcode = FindInstructionInfo(value.op)->opcode;
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.op, reason)); };

  // The type comes from the operands that have one, constants get it.
  const size_t typed = opcode == SpvOpSelect ? 1 : 0;
  std::vector<std::optional<EmittedValue>> operands(value.operands.size());
  uint32_t scalar = 0;
  for (size_t i = 0; i < operands.size(); ++i) {
    if (IsUntyped(value.operands[i])) continue;
    auto operand = Emit(value.operands[i], ctx);
    if (!operand) return operand;
    if (i >= typed) {
      if (scalar == 0) scalar = operand->scalar;
      if (operand->scalar != scalar) return fail("its operands have different types");
    }
    if (!IsOfKind(program.ScalarType(operand->scalar), signature.operands[i]) && (opcode != SpvOpSelect || i == 0)) {
      return fail(std::format("operand {} has the wrong type", i));
    }
    operands[i] = std::move(*operand);
  }
  if (scalar == 0) return fail("all of its operands are constants, give one a type");
  for (size_t i = 0; i < operands.size(); ++i) {
    if (operands[i]) continue;
    if (i < typed) return fail("its condition is a constant");
    auto operand = EmitAs(value.operands[i], scalar, ctx);
    if (!operand) return fail(operand.error());
    operands[i] = std::move(*operand);
  }
  const ComponentType type = program.ScalarType(scalar);
  if (type == ComponentType::F64 && HasNoDoubles(opcode)) return fail("it doesn't work with 64 bit numbers");

  uint32_t width = 1;
  for (const auto& operand : operands) width = std::max(width, static_cast<uint32_t>(operand->components.size()));
  if (width > 4) return fail("a value has more than 4 components");
  for (const auto& operand : operands) {
    const size_t count = operand->components.size();
    if (count != width && count != 1) return fail(std::format("its operands have {} and {} components", count, width));
  }
  if (opcode == SpvOpDot && width == 1) return fail("its operands have one component, not a vector's");

  uint32_t result = scalar;
  if (signature.result != '=') {
    const ComponentType wanted = signature.result == 'b' ? ComponentType::I1 : *value.type;
    if (!IsOfKind(wanted, signature.result)) return fail("its type doesn't fit");
    if (opcode == SpvOpBitcast && BitsOf(wanted) != BitsOf(type)) return fail("its type has another size");
    const auto added = FindOrAddType(program, wanted);
    if (!added) return fail(added.error());
    result = *added;
    if (opcode == SpvOpBitcast && result == scalar) return operands[0].value();
  }

  std::vector<uint32_t> ids;
  for (const auto& operand : operands) ids.push_back(ComposeValue(*operand, width, ctx));
  if (opcode == SpvOpDot) width = 1;
  const uint32_t id = program.Insert(ctx.before, opcode, program.AddVectorType(result, width), std::move(ids), ctx.owner);
  return EmittedValue{.components = program.ComponentsOf(id), .scalar = result};
}

std::expected<EmittedValue, std::string> EmitWhole(const EmitValue& value, const EmitContext& ctx) {
  if (!value.op.empty()) return EmitOp(value, ctx);
  if (!value.function.empty()) return EmitFunction(value, ctx);
  if (!value.resource.empty()) return EmitResource(value, ctx);
  if (!value.capture.empty()) return ctx.resolve(value.capture);
  if (!value.type) return std::unexpected("a constant that isn't an operand needs a type");
  const auto numbers = ResolveConstant(*value.constant, ctx.execution.variables);
  if (!numbers) return std::unexpected(numbers.error());
  const auto scalar = FindOrAddType(ctx.program, *value.type);
  if (!scalar) return std::unexpected(scalar.error());
  return MakeConstant(ctx.program, *numbers, *scalar);
}

std::expected<EmittedValue, std::string> Emit(const EmitValue& value, const EmitContext& ctx) {
  auto emitted = EmitWhole(value, ctx);
  if (!emitted || value.components.empty()) return emitted;
  std::vector<Component> picked;
  for (const char component : value.components) {
    const size_t index = std::string_view("xyzw").find(component);
    if (index >= emitted->components.size()) return std::unexpected(std::format("a value of {} components has no '{}'", emitted->components.size(), component));
    picked.push_back(emitted->components[index]);
  }
  emitted->components = std::move(picked);
  return emitted;
}

}  // namespace

std::expected<EmitResult, std::string> EmitInstruction(const EmitPattern& pattern, const EmitContext& ctx) {
  const size_t first = ctx.program.Insertions().size();
  auto emitted = Emit(pattern, ctx);
  if (!emitted) return std::unexpected(std::move(emitted.error()));
  EmitResult result;
  if (!emitted->components.empty()) result.value = std::move(*emitted);
  for (const Insertion& insertion : ctx.program.Insertions().subspan(first)) {
    if (insertion.before == ctx.before) result.instructions.push_back(insertion.instruction);
  }
  return result;
}

bool EmitHasEffect(const EmitValue& value, const dxp::ValidationContext& context) {
  return FindEffect(value.op) != nullptr || context.output_writing_functions.contains(value.function) || std::ranges::any_of(value.operands, [&](const EmitValue& operand) { return EmitHasEffect(operand, context); });
}

bool EmitHasValue(const EmitValue& value, const dxp::ValidationContext& context) {
  if (!value.function.empty()) return !context.void_functions.contains(value.function);
  const Effect* effect = FindEffect(value.op);
  return effect == nullptr || effect->has_value;
}

uint32_t ComposeValue(const EmittedValue& value, uint32_t width, const EmitContext& ctx) {
  std::vector<Component> components = value.components;
  if (components.size() == 1) components.resize(width, components[0]);
  if (!value.constant || width == 1) return ctx.program.Compose(ctx.before, components, value.scalar, ctx.owner);
  std::vector<uint32_t> ids;
  for (const Component& component : components) ids.push_back(component.id);
  return ctx.program.AddConstantVector(ctx.program.AddVectorType(value.scalar, width), std::move(ids));
}

std::expected<void, std::string> ValidateEmitOp(std::string_view op, size_t operands, bool typed) {
  size_t wanted = 0;
  bool needs_type = false;
  bool has_value = true;
  if (op == "saturate") {
    wanted = 1;
  } else if (op == "mad") {
    wanted = 3;
  } else if (op == kConstruct) {
    if (operands < 2 || operands > 4) return std::unexpected(std::format("'{}' has 2 to 4 operands, not {}", op, operands));
    wanted = operands;
  } else if (const ImageRead* read = FindImageRead(op)) {
    wanted = read->operands;
  } else if (const Effect* effect = FindEffect(op)) {
    wanted = effect->operands;
    has_value = effect->has_value;
  } else if (const Signature* signature = FindSignature(op)) {
    wanted = signature->operands.size();
    needs_type = signature->result != '=' && signature->result != 'b';
  } else {
    return std::unexpected(std::format("'{}' can't be emitted", op));
  }
  if (operands != wanted) return std::unexpected(std::format("'{}' has {} operands, not {}", op, wanted, operands));
  if (typed != needs_type) return std::unexpected(std::format("'{}' {}", op, needs_type ? "needs a type" : has_value ? "has the type of its operands"
                                                                                                                     : "has no result, so it has no type"));
  return {};
}

}  // namespace dxp::spirv::step::common
