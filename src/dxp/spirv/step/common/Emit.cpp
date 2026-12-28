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

constexpr uint32_t kVector = 5;  // See Signature::takes.

/// @brief What an instruction takes and makes, so that a rule can't make one the module can't have.
struct Signature {
  std::string_view op;
  /// @brief A letter per operand: `f` float, `i` integer, `u` unsigned integer, `b` bool, `*` any number, `a` these or
  /// bool. They have the same type, and so has `s`, which is a scalar. Others have a type of their own: `c` a condition,
  /// `e` an integer, `n` an integer that is a scalar, `x` the same without a sign.
  std::string_view operands;
  /// @brief `=` the operands' type, or a letter as above: then it has another one, of `result_component_type` unless it's bool. `U`, `F`
  /// and `D` are always 32 bit unsigned, 32 bit float and 64 bit float. `2`: a structure of two results.
  char result = '=';
  uint32_t takes = 0;  ///< The components of the operands that aren't scalars, 0 for any number, kVector for 2 to 4.
  uint32_t gives = 0;  ///< The components of the result, 0 for as many as the operands have.
  uint32_t bits = 0;   ///< The size of the operands' type, 0 for any.
};

constexpr Signature kSignatures[] = {
    {"FNegate", "f"},
    {"FAdd", "ff"},
    {"FSub", "ff"},
    {"FMul", "ff"},
    {"FDiv", "ff"},
    {"FRem", "ff"},
    {"FMod", "ff"},
    {"Dot", "ff", '=', kVector, 1},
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
    {"BitFieldInsert", "iinn", '=', 0, 0, 32},
    {"BitFieldSExtract", "inn", '=', 0, 0, 32},
    {"BitFieldUExtract", "inn", '=', 0, 0, 32},
    {"BitReverse", "i", '=', 0, 0, 32},
    {"BitCount", "i", '=', 0, 0, 32},
    {"IAddCarry", "uu", '2'},
    {"ISubBorrow", "uu", '2'},
    {"UMulExtended", "uu", '2'},
    {"SMulExtended", "ii", '2'},
    {"SDot", "ii", '=', 1, 1, 32},
    {"UDot", "uu", '=', 1, 1, 32},
    {"Any", "b", '=', kVector, 1},
    {"All", "b", '=', kVector, 1},
    {"LogicalEqual", "bb"},
    {"LogicalNotEqual", "bb"},
    {"LogicalOr", "bb"},
    {"LogicalAnd", "bb"},
    {"LogicalNot", "b"},
    {"Select", "caa"},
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
    {"UConvert", "i", 'u'},
    {"SConvert", "i", 'i'},
    {"FConvert", "f", 'f'},
    {"QuantizeToF16", "f", '=', 0, 0, 32},
    {"Bitcast", "*", '*'},
    {"VectorExtractDynamic", "an", '=', kVector, 1},
    {"VectorInsertDynamic", "asn", '=', kVector},
    {"DPdx", "f", '=', 0, 0, 32},
    {"DPdy", "f", '=', 0, 0, 32},
    {"Fwidth", "f", '=', 0, 0, 32},
    {"DPdxFine", "f", '=', 0, 0, 32},
    {"DPdyFine", "f", '=', 0, 0, 32},
    {"FwidthFine", "f", '=', 0, 0, 32},
    {"DPdxCoarse", "f", '=', 0, 0, 32},
    {"DPdyCoarse", "f", '=', 0, 0, 32},
    {"FwidthCoarse", "f", '=', 0, 0, 32},
    {"GroupNonUniformElect", "", 'b', 0, 1},
    {"GroupNonUniformAll", "b", '=', 1, 1},
    {"GroupNonUniformAny", "b", '=', 1, 1},
    {"GroupNonUniformAllEqual", "a", 'b', 0, 1},
    {"GroupNonUniformBroadcast", "ax"},
    {"GroupNonUniformBroadcastFirst", "a"},
    {"GroupNonUniformBallot", "b", 'U', 1, 4},
    {"GroupNonUniformBallotBitCount", "u", '=', 4, 1, 32},
    {"GroupNonUniformShuffle", "ax"},
    {"GroupNonUniformIAdd", "i"},
    {"GroupNonUniformFAdd", "f"},
    {"GroupNonUniformIMul", "i"},
    {"GroupNonUniformFMul", "f"},
    {"GroupNonUniformSMin", "i"},
    {"GroupNonUniformUMin", "u"},
    {"GroupNonUniformFMin", "f"},
    {"GroupNonUniformSMax", "i"},
    {"GroupNonUniformUMax", "u"},
    {"GroupNonUniformFMax", "f"},
    {"GroupNonUniformBitwiseAnd", "i"},
    {"GroupNonUniformBitwiseOr", "i"},
    {"GroupNonUniformBitwiseXor", "i"},
    {"GroupNonUniformQuadBroadcast", "ax"},
    {"GroupNonUniformQuadSwap", "ax"},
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
    {"GLSL.Asinh", "f"},
    {"GLSL.Acosh", "f"},
    {"GLSL.Atanh", "f"},
    {"GLSL.Atan2", "ff"},
    {"GLSL.Pow", "ff"},
    {"GLSL.Exp", "f"},
    {"GLSL.Log", "f"},
    {"GLSL.Exp2", "f"},
    {"GLSL.Log2", "f"},
    {"GLSL.Sqrt", "f"},
    {"GLSL.InverseSqrt", "f"},
    {"GLSL.ModfStruct", "f", '2'},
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
    {"GLSL.FrexpStruct", "f", '2'},
    {"GLSL.Ldexp", "fe"},
    {"GLSL.PackSnorm4x8", "f", 'U', 4, 1, 32},
    {"GLSL.PackUnorm4x8", "f", 'U', 4, 1, 32},
    {"GLSL.PackSnorm2x16", "f", 'U', 2, 1, 32},
    {"GLSL.PackUnorm2x16", "f", 'U', 2, 1, 32},
    {"GLSL.PackHalf2x16", "f", 'U', 2, 1, 32},
    {"GLSL.PackDouble2x32", "i", 'D', 2, 1, 32},
    {"GLSL.UnpackSnorm2x16", "i", 'F', 1, 2, 32},
    {"GLSL.UnpackUnorm2x16", "i", 'F', 1, 2, 32},
    {"GLSL.UnpackHalf2x16", "i", 'F', 1, 2, 32},
    {"GLSL.UnpackSnorm4x8", "i", 'F', 1, 4, 32},
    {"GLSL.UnpackUnorm4x8", "i", 'F', 1, 4, 32},
    {"GLSL.UnpackDouble2x32", "f", 'U', 1, 2, 64},
    {"GLSL.Length", "f", '=', 0, 1},
    {"GLSL.Distance", "ff", '=', 0, 1},
    {"GLSL.Cross", "ff", '=', 3},
    {"GLSL.Normalize", "f"},
    {"GLSL.FaceForward", "fff"},
    {"GLSL.Reflect", "ff"},
    {"GLSL.Refract", "ffs"},
    {"GLSL.FindILsb", "i", '=', 0, 0, 32},
    {"GLSL.FindSMsb", "i", '=', 0, 0, 32},
    {"GLSL.FindUMsb", "i", '=', 0, 0, 32},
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
  std::expected<EmittedValue, std::string> (*make)(const EmitOperand& value, const EmitContext& ctx) = nullptr;
};

std::expected<EmittedValue, std::string> EmitLoadOutput(const EmitOperand& value, const EmitContext& ctx);
std::expected<EmittedValue, std::string> EmitStoreOutput(const EmitOperand& value, const EmitContext& ctx);
std::expected<EmittedValue, std::string> EmitKill(const EmitOperand& value, const EmitContext& ctx);

constexpr Effect kEffects[] = {
    {.op = "Nop", .make = [](const EmitOperand&, const EmitContext& ctx) -> std::expected<EmittedValue, std::string> {
       ctx.program.Insert(ctx.before, SpvOpNop, 0, {}, ctx.owner);
       return EmittedValue{};
     }},
    {.op = "Kill", .operands = 1, .make = EmitKill},
    {.op = "LoadOutput", .operands = 1, .has_value = true, .make = EmitLoadOutput},
    {.op = "StoreOutput", .operands = 2, .make = EmitStoreOutput},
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
      return kind == 'f' || kind == '*' || kind == 'a' || kind == 's';
    case ComponentType::U8:
    case ComponentType::U16:
    case ComponentType::U32:
    case ComponentType::U64:
      return kind != 'f' && kind != 'b' && kind != 'c';
    case ComponentType::I8:
    case ComponentType::I16:
    case ComponentType::I32:
    case ComponentType::I64:
      return kind != 'u' && kind != 'x' && kind != 'f' && kind != 'b' && kind != 'c';
    case ComponentType::I1:
      return kind == 'b' || kind == 'c' || kind == 'a' || kind == 's';
    default:
      return false;
  }
}

/// @brief An operand that doesn't have the type of the others.
bool HasOwnType(char kind) { return kind == 'c' || kind == 'e' || kind == 'n' || kind == 'x'; }

/// @brief An operand with one component, whatever the others have.
bool IsScalar(char kind) { return kind == 'n' || kind == 'x' || kind == 's'; }

/// @brief A result that isn't of the operands' type, and that the instruction doesn't know.
bool NeedsType(char result) { return result == 'f' || result == 'i' || result == 'u' || result == '*'; }

static_assert(static_cast<uint32_t>(GroupOperation::Reduce) == SpvGroupOperationReduce && static_cast<uint32_t>(GroupOperation::InclusiveScan) == SpvGroupOperationInclusiveScan && static_cast<uint32_t>(GroupOperation::ExclusiveScan) == SpvGroupOperationExclusiveScan);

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

/// @brief What the module needs for an instruction of a group.
SpvCapability CapabilityOfGroup(uint32_t opcode) {
  switch (opcode) {
    case SpvOpGroupNonUniformElect:
      return SpvCapabilityGroupNonUniform;
    case SpvOpGroupNonUniformAll:
    case SpvOpGroupNonUniformAny:
    case SpvOpGroupNonUniformAllEqual:
      return SpvCapabilityGroupNonUniformVote;
    case SpvOpGroupNonUniformBroadcast:
    case SpvOpGroupNonUniformBroadcastFirst:
    case SpvOpGroupNonUniformBallot:
    case SpvOpGroupNonUniformBallotBitCount:
      return SpvCapabilityGroupNonUniformBallot;
    case SpvOpGroupNonUniformShuffle:
      return SpvCapabilityGroupNonUniformShuffle;
    case SpvOpGroupNonUniformQuadBroadcast:
    case SpvOpGroupNonUniformQuadSwap:
      return SpvCapabilityGroupNonUniformQuad;
    default:
      return SpvCapabilityGroupNonUniformArithmetic;
  }
}

bool IsDerivative(uint32_t opcode) { return opcode >= SpvOpDPdx && opcode <= SpvOpFwidthCoarse; }

EmitOperand MakeOp(std::string op, std::vector<EmitOperand> operands, std::optional<ComponentType> type = std::nullopt) {
  EmitOperand value;
  value.result_component_type = type;
  value.opcode = std::move(op);
  value.operands = std::move(operands);
  return value;
}

EmitOperand MakeNumber(double number) {
  EmitOperand value;
  value.constant = number;
  return value;
}

EmitOperand MakeCapture(std::string name) {
  EmitOperand value;
  value.capture = std::move(name);
  return value;
}

/// @brief An instruction of D3D with a result for every number, where SPIR-V's is undefined for some.
struct Group {
  std::string_view name;
  ComponentType type = ComponentType::Invalid;  ///< Of the operands.
  size_t operands = 0;
  EmitOperand (*make)() = nullptr;  ///< Of the operands, as the captures `a` and `b`.
};

/// @brief Both results of D3D's udiv are ~0 for a divisor of 0.
template <SpvOp Opcode>
EmitOperand MakeDivision() {
  const EmitOperand is_zero = MakeOp("IEqual", {MakeCapture("b"), MakeNumber(0.0)});
  const EmitOperand divisor = MakeOp("Select", {is_zero, MakeNumber(1.0), MakeCapture("b")});
  return MakeOp("Select", {is_zero, MakeNumber(4294967295.0), MakeOp(Opcode == SpvOpUDiv ? "UDiv" : "UMod", {MakeCapture("a"), divisor})});
}

constexpr Group kGroups[] = {
    // Clamped to the last floats in range, as the integers' own limits aren't floats. NaN becomes 0.
    {"ftoi", ComponentType::F32, 1, [] {
       const EmitOperand inside = MakeOp("GLSL.NClamp", {MakeCapture("a"), MakeNumber(-2147483648.0), MakeNumber(2147483520.0)});
       const EmitOperand above = MakeOp("FOrdGreaterThanEqual", {MakeCapture("a"), MakeNumber(2147483648.0)});
       const EmitOperand number = MakeOp("Select", {above, MakeNumber(2147483647.0), MakeOp("ConvertFToS", {inside}, ComponentType::I32)});
       return MakeOp("Select", {MakeOp("IsNan", {MakeCapture("a")}), MakeNumber(0.0), number});
     }},
    {"ftou", ComponentType::F32, 1, [] {
       const EmitOperand inside = MakeOp("GLSL.NClamp", {MakeCapture("a"), MakeNumber(0.0), MakeNumber(4294967040.0)});
       const EmitOperand above = MakeOp("FOrdGreaterThanEqual", {MakeCapture("a"), MakeNumber(4294967296.0)});
       return MakeOp("Select", {above, MakeNumber(4294967295.0), MakeOp("ConvertFToU", {inside}, ComponentType::U32)});
     }},
    {"udiv", ComponentType::U32, 2, MakeDivision<SpvOpUDiv>},
    {"umod", ComponentType::U32, 2, MakeDivision<SpvOpUMod>},
};

const Group* FindGroup(std::string_view name) {
  const auto* found = std::ranges::find(kGroups, name, &Group::name);
  return found != std::end(kGroups) ? found : nullptr;
}

/// @brief A constant that gets the type of what it is used with.
bool IsUntyped(const EmitOperand& value) { return value.constant && !value.component_type; }

std::expected<EmittedValue, std::string> Emit(const EmitOperand& value, const EmitContext& ctx);

/// @brief The value, or a constant of this type.
std::expected<EmittedValue, std::string> EmitAs(const EmitOperand& value, uint32_t scalar, const EmitContext& ctx) {
  if (!IsUntyped(value)) return Emit(value, ctx);
  const auto numbers = ResolveConstantValues(*value.constant, ctx.execution.variables);
  if (!numbers) return std::unexpected(numbers.error());
  return MakeConstant(ctx.program, *numbers, scalar);
}

std::expected<const AddedResource*, std::string> FindAdded(const std::string& handle, const EmitContext& ctx) {
  const auto found = ctx.execution.resources.find(handle);
  if (found == ctx.execution.resources.end()) return std::unexpected(std::format("'{}' wasn't added, its step didn't run", handle));
  return &found->second;
}

/// @brief The numbers of an input, or of a cbuffer's field.
std::expected<EmittedValue, std::string> EmitResource(const EmitOperand& value, const EmitContext& ctx) {
  const std::string& handle = value.cbuffer_field ? value.cbuffer_field->handle : value.handle;
  const auto resource = FindAdded(handle, ctx);
  if (!resource) return std::unexpected(resource.error());
  ShaderProgram& program = ctx.program;
  const auto load = [&](uint32_t type, uint32_t pointer) {
    const uint32_t id = program.Insert(ctx.before, SpvOpLoad, type, {pointer}, ctx.owner);
    return EmittedValue{.components = program.ComponentsOf(id), .scalar = program.ShapeOf(type)->scalar};
  };
  if ((*resource)->binding_class == BindingClass::Input && !value.cbuffer_field) {
    if ((*resource)->path.empty()) return load((*resource)->type, (*resource)->variable);
    std::vector<uint32_t> operands = {(*resource)->variable};
    for (const uint32_t index : (*resource)->path) operands.push_back(program.AddConstant(program.AddType(SpvOpTypeInt, {32, 0}), index));
    return load((*resource)->type, program.Insert(ctx.before, SpvOpAccessChain, program.AddType(SpvOpTypePointer, {(*resource)->storage, (*resource)->type}), std::move(operands), ctx.owner));
  }
  if ((*resource)->binding_class == BindingClass::Output && !value.cbuffer_field) return std::unexpected(std::format("'{}' is an output, only LoadOutput reads one", handle));
  if ((*resource)->binding_class != BindingClass::CBuffer || !value.cbuffer_field) return std::unexpected(std::format("'{}' has no value of its own", handle));
  const std::vector<dxp::CBufferField>& fields = (*resource)->layout.fields;
  const auto field = std::ranges::find(fields, value.cbuffer_field->field, &dxp::CBufferField::name);
  if (field == fields.end()) return std::unexpected(std::format("'{}' has no field '{}'", handle, value.cbuffer_field->field));
  const uint32_t member = static_cast<uint32_t>(field - fields.begin());
  const std::array path = {member};
  const uint32_t type = program.TypeAt((*resource)->type, path);
  const uint32_t pointer = program.AddType(SpvOpTypePointer, {SpvStorageClassUniform, type});
  const uint32_t index = program.AddConstant(program.AddType(SpvOpTypeInt, {32, 0}), member);
  return load(type, program.Insert(ctx.before, SpvOpAccessChain, pointer, {(*resource)->variable, index}, ctx.owner));
}

std::expected<EmittedValue, std::string> EmitImageRead(const EmitOperand& value, const ImageRead& read, const EmitContext& ctx) {
  ShaderProgram& program = ctx.program;
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  const auto load = [&](size_t operand, BindingClass wanted) -> std::expected<const AddedResource*, std::string> {
    const std::string& handle = value.operands[operand].handle;
    if (handle.empty()) return fail(std::format("operand {} isn't a resource", operand));
    const auto resource = FindAdded(handle, ctx);
    if (!resource) return fail(resource.error());
    if ((*resource)->binding_class != wanted) return fail(std::format("'{}' isn't a {}", handle, wanted == BindingClass::Texture ? "texture" : "sampler"));
    return *resource;
  };
  const auto texture = load(0, BindingClass::Texture);
  if (!texture) return std::unexpected(texture.error());
  const dxp::sm6::ResourceKind kind = *(*texture)->kind;
  if (kind == dxp::sm6::ResourceKind::Texture2DMS || kind == dxp::sm6::ResourceKind::Texture2DMSArray || kind == dxp::sm6::ResourceKind::TypedBuffer) return fail(std::format("'{}' has no levels of detail", value.operands[0].handle));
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
  const uint32_t id = program.Insert(ctx.before, FindInstructionInfo(value.opcode)->opcode, program.AddVectorType((*texture)->scalar, 4), std::move(operands), ctx.owner);
  return EmittedValue{.components = program.ComponentsOf(id), .scalar = (*texture)->scalar};
}

/// @brief What the first operand of LoadOutput and StoreOutput names: an added output, or one that a pattern has found.
struct OutputPlace {
  uint32_t pointer = 0;
  std::vector<uint32_t> path;  ///< From there to the number or vector.
  uint32_t variable = 0;       ///< 0 when it isn't known, in a function that gets the pointer.
  Shape shape;
  std::vector<uint32_t> components;  ///< Those that are read or written.
};

std::expected<OutputPlace, std::string> FindOutput(const EmitOperand& output, const EmitContext& ctx) {
  const ShaderProgram& program = ctx.program;
  const std::string& name = output.handle.empty() ? output.capture : output.handle;
  if (name.empty()) return std::unexpected("operand 0 isn't an output");
  OutputPlace place;
  uint32_t type = 0;
  if (!output.handle.empty()) {
    const auto resource = FindAdded(name, ctx);
    if (!resource) return std::unexpected(resource.error());
    if ((*resource)->binding_class != BindingClass::Output) return std::unexpected(std::format("'{}' isn't an output", name));
    place = {.pointer = (*resource)->variable, .path = (*resource)->path, .variable = (*resource)->variable};
    type = (*resource)->type;
  } else {
    const auto pointer = ctx.resolve_pointer(name);
    if (!pointer) return std::unexpected(pointer.error());
    const uint32_t declared = program.FindDefinition(program.TypeOf(pointer->id));
    const Instruction* pointer_type = declared != kNone ? &program.Instructions()[declared] : nullptr;
    if (pointer_type == nullptr || pointer_type->opcode != SpvOpTypePointer || pointer_type->operands[0] != SpvStorageClassOutput) return std::unexpected(std::format("'{}' isn't a pointer to an output", name));
    place.pointer = pointer->id;
    if (const auto part = program.FindVariable(*pointer)) place.variable = part->variable;
    type = pointer_type->operands[1];
  }
  const auto shape = program.ShapeOf(type);
  if (!shape) return std::unexpected(std::format("'{}' isn't a number or a vector", name));
  place.shape = *shape;
  for (const char component : output.components.empty() ? std::string_view("xyzw").substr(0, shape->count) : std::string_view(output.components)) {
    const auto index = static_cast<uint32_t>(std::string_view("xyzw").find(component));
    if (index >= shape->count) return std::unexpected(std::format("'{}' has {} components and no '{}'", name, shape->count, component));
    if (std::ranges::contains(place.components, index)) return std::unexpected(std::format("'{}' has the component '{}' twice", name, component));
    place.components.push_back(index);
  }
  return place;
}

/// @brief A pointer to the output, or to one component of it.
uint32_t PointTo(const OutputPlace& output, std::optional<uint32_t> component, const EmitContext& ctx) {
  ShaderProgram& program = ctx.program;
  std::vector<uint32_t> path = output.path;
  if (component) path.push_back(*component);
  if (path.empty()) return output.pointer;
  const uint32_t number = program.AddType(SpvOpTypeInt, {32, 0});
  std::vector<uint32_t> operands = {output.pointer};
  for (const uint32_t index : path) operands.push_back(program.AddConstant(number, index));
  const uint32_t type = component ? output.shape.scalar : program.AddVectorType(output.shape.scalar, output.shape.count);
  return program.Insert(ctx.before, SpvOpAccessChain, program.AddType(SpvOpTypePointer, {SpvStorageClassOutput, type}), std::move(operands), ctx.owner);
}

/// @brief An execution mode can promise the depth test what a pixel shader writes to FragDepth. It's only there to make the
/// test faster, so it goes when a rule writes another depth.
std::expected<void, std::string> PrepareDepth(ShaderProgram& program) {
  constexpr std::array kPromises = {SpvExecutionModeDepthGreater, SpvExecutionModeDepthLess, SpvExecutionModeDepthUnchanged, SpvExecutionModeEarlyAndLateFragmentTestsAMD};  // The last one needs one of the others.
  for (uint32_t i = 0; i < program.FirstFunction(); ++i) {
    const Instruction& instruction = program.Instructions()[i];
    if (instruction.opcode != SpvOpExecutionMode) continue;
    if (instruction.operands[1] == SpvExecutionModeEarlyFragmentTests) return std::unexpected("the depth test comes before the shader (EarlyFragmentTests), so 'FragDepth' would do nothing");
    if (std::ranges::contains(kPromises, instruction.operands[1])) program.Remove(i);
  }
  return {};
}

std::expected<EmittedValue, std::string> EmitLoadOutput(const EmitOperand& value, const EmitContext& ctx) {
  const auto output = FindOutput(value.operands[0], ctx);
  if (!output) return std::unexpected(std::format("can't emit '{}': {}", value.opcode, output.error()));
  ShaderProgram& program = ctx.program;
  const uint32_t id = program.Insert(ctx.before, SpvOpLoad, program.AddVectorType(output->shape.scalar, output->shape.count), {PointTo(*output, std::nullopt, ctx)}, ctx.owner);
  EmittedValue loaded{.scalar = output->shape.scalar};
  for (const uint32_t component : output->components) loaded.components.push_back(program.ComponentOf(id, component));
  ctx.execution.output_reads.push_back({value.operands[0].handle.empty() ? value.operands[0].capture : value.operands[0].handle, loaded.components});
  return loaded;
}

std::expected<EmittedValue, std::string> EmitStoreOutput(const EmitOperand& value, const EmitContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  ShaderProgram& program = ctx.program;
  const auto output = FindOutput(value.operands[0], ctx);
  if (!output) return fail(output.error());
  const auto stored = EmitAs(value.operands[1], output->shape.scalar, ctx);
  if (!stored) return stored;
  if (stored->scalar != output->shape.scalar) return fail("the value has another type than the output");
  const size_t width = output->components.size();
  if (stored->components.size() != width && stored->components.size() != 1) return fail(std::format("the value has {} components, not {}", stored->components.size(), width));
  if (output->variable != 0 && program.FindDecoration(output->variable, SpvDecorationBuiltIn) == SpvBuiltInFragDepth) {
    if (auto prepared = PrepareDepth(program); !prepared) return fail(prepared.error());
  }
  const auto store = [&](std::optional<uint32_t> component, const EmittedValue& part, uint32_t count) {
    const uint32_t pointer = PointTo(*output, component, ctx);
    program.Insert(ctx.before, SpvOpStore, 0, {pointer, ComposeValue(part, count, ctx)}, ctx.owner);
  };
  if (std::ranges::is_sorted(output->components) && width == output->shape.count) {
    store(std::nullopt, *stored, output->shape.count);
    return EmittedValue{};
  }
  // One at a time, so the others are left alone.
  for (size_t i = 0; i < width; ++i) store(output->components[i], {.components = {stored->components[stored->components.size() == 1 ? 0 : i]}, .scalar = stored->scalar, .constant = stored->constant}, 1);
  return EmittedValue{};
}

std::expected<EmittedValue, std::string> EmitKill(const EmitOperand& value, const EmitContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  if (!ctx.program.IsPixelShader()) return fail("only a pixel shader can discard its pixel");
  const auto condition = EmitAs(value.operands[0], ctx.program.AddType(SpvOpTypeBool, {}), ctx);
  if (!condition) return condition;
  if (ctx.program.ScalarType(condition->scalar) != ComponentType::I1) return fail("operand 0 has the wrong type");
  if (condition->components.size() != 1) return fail(std::format("operand 0 has {} components, not one", condition->components.size()));
  ctx.program.InsertKill(ctx.before, ComposeValue(*condition, 1, ctx), ctx.owner);
  return EmittedValue{};
}

/// @brief One vector of all components. It is only made where it's used.
std::expected<EmittedValue, std::string> EmitConstruct(const EmitOperand& value, const EmitContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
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
  if (scalar == 0) return fail("all of its operands are constants, give one a component_type");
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
void PassConstants(EmitOperand& value, const std::map<std::string, const EmitOperand*>& constants) {
  for (EmitOperand& operand : value.operands) PassConstants(operand, constants);
  const auto constant = value.capture.empty() ? constants.end() : constants.find(value.capture);
  if (constant != constants.end()) value = *constant->second;
}

std::expected<EmittedValue, std::string> EmitFunction(const EmitOperand& value, const EmitContext& ctx) {
  const auto found = ctx.execution.functions.find(value.function_name);
  if (found == ctx.execution.functions.end()) return std::unexpected(std::format("the function '{}' wasn't declared, its step didn't run", value.function_name));
  const DeclareFunctionStep& function = *found->second;
  std::map<std::string, const EmitOperand*> constants;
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
  body.resolve_pointer = [](const std::string& name) -> std::expected<Component, std::string> { return std::unexpected(std::format("'{}' is a value, not an output", name)); };
  const auto emit = [&](EmitOperand inner) -> std::expected<EmittedValue, std::string> {
    PassConstants(inner, constants);
    auto emitted = Emit(inner, body);
    if (!emitted) return std::unexpected(std::format("in '{}': {}", function.name, emitted.error()));
    return emitted;
  };
  for (const EmitPattern& pattern : function.emits) {
    auto emitted = emit(pattern);
    if (!emitted) return emitted;
    if (!pattern.name.empty()) values.emplace(pattern.name, std::move(*emitted));
  }
  return IsEmpty(function.return_value) ? EmittedValue{} : emit(function.return_value);
}

std::expected<EmittedValue, std::string> EmitGroup(const EmitOperand& value, const Group& group, const EmitContext& ctx) {
  constexpr std::array kNames = {"a", "b"};
  std::map<std::string, EmittedValue> values;
  for (size_t i = 0; i < value.operands.size(); ++i) {
    EmitOperand operand = value.operands[i];
    if (IsUntyped(operand)) operand.component_type = group.type;
    auto emitted = Emit(operand, ctx);
    if (!emitted) return emitted;
    if (ctx.program.ScalarType(emitted->scalar) != group.type) return std::unexpected(std::format("can't emit '{}': operand {} has the wrong type", value.opcode, i));
    values.emplace(kNames[i], std::move(*emitted));
  }
  EmitContext body = ctx;
  body.resolve = [&](const std::string& name) -> std::expected<EmittedValue, std::string> { return values.at(name); };
  return Emit(group.make(), body);
}

/// @brief The two members of what the instruction makes from numbers, as a value of two components.
std::expected<EmittedValue, std::string> EmitPair(uint32_t opcode, std::vector<uint32_t> operands, uint32_t scalar, const EmitContext& ctx) {
  ShaderProgram& program = ctx.program;
  const bool is_frexp = opcode == (kGlsl | GLSLstd450FrexpStruct);
  const uint32_t second = is_frexp ? program.AddType(SpvOpTypeInt, {32, 1}) : scalar;
  const uint32_t id = program.Insert(ctx.before, opcode, program.AddType(SpvOpTypeStruct, {scalar, second}), std::move(operands), ctx.owner);
  EmittedValue pair{.components = {{id, {0}}, {id, {1}}}, .scalar = scalar};
  // Components have the same type, so the exponent is a float, as HLSL's.
  if (is_frexp) {
    const uint32_t exponent = program.Compose(ctx.before, std::span(pair.components).last(1), second, ctx.owner);
    pair.components[1] = {program.Insert(ctx.before, SpvOpConvertSToF, scalar, {exponent}, ctx.owner)};
  }
  return pair;
}

std::expected<EmittedValue, std::string> EmitOp(const EmitOperand& value, const EmitContext& ctx) {
  // As D3D's: NaN becomes 0.
  if (value.opcode == "saturate") return EmitOp(MakeOp("GLSL.NClamp", {value.operands[0], MakeNumber(0.0), MakeNumber(1.0)}), ctx);
  if (value.opcode == "mad") return EmitOp(MakeOp("FAdd", {MakeOp("FMul", {value.operands[0], value.operands[1]}), value.operands[2]}), ctx);

  if (const Group* group = FindGroup(value.opcode)) return EmitGroup(value, *group, ctx);
  if (value.opcode == kConstruct) return EmitConstruct(value, ctx);
  if (const ImageRead* read = FindImageRead(value.opcode)) return EmitImageRead(value, *read, ctx);
  if (const Effect* effect = FindEffect(value.opcode)) return effect->make(value, ctx);

  ShaderProgram& program = ctx.program;
  const Signature& signature = *FindSignature(value.opcode);
  const InstructionInfo& info = *FindInstructionInfo(value.opcode);
  const uint32_t opcode = info.opcode;
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.opcode, reason)); };
  const bool has_groups = program.MajorVersion() > 1 || program.MinorVersion() >= 3;
  if (info.IsOfGroup() && !has_groups) return fail(std::format("it needs SPIR-V 1.3, the module has {}.{}", program.MajorVersion(), program.MinorVersion()));

  // The type comes from the operands that have one, constants get it.
  std::vector<std::optional<EmittedValue>> operands(value.operands.size());
  uint32_t scalar = 0;
  for (size_t i = 0; i < operands.size(); ++i) {
    if (IsUntyped(value.operands[i])) continue;
    auto operand = Emit(value.operands[i], ctx);
    if (!operand) return operand;
    const char kind = signature.operands[i];
    if (!HasOwnType(kind)) {
      if (scalar == 0) scalar = operand->scalar;
      if (operand->scalar != scalar) return fail("its operands have different types");
    }
    if (!IsOfKind(program.ScalarType(operand->scalar), kind)) return fail(std::format("operand {} has the wrong type", i));
    operands[i] = std::move(*operand);
  }
  if (scalar == 0 && !operands.empty()) return fail("all of its operands are constants, give one a component_type");
  const ComponentType type = operands.empty() ? ComponentType::Invalid : program.ScalarType(scalar);
  for (size_t i = 0; i < operands.size(); ++i) {
    if (operands[i]) continue;
    const char kind = signature.operands[i];
    if (kind == 'c') return fail("its condition is a constant");
    if (!HasOwnType(kind) && !IsOfKind(type, kind)) return fail(std::format("operand {} has the wrong type", i));
    auto operand = EmitAs(value.operands[i], HasOwnType(kind) ? program.AddType(SpvOpTypeInt, {32, kind == 'x' ? 0U : 1U}) : scalar, ctx);
    if (!operand) return fail(operand.error());
    operands[i] = std::move(*operand);
  }
  if (type == ComponentType::F64 && HasNoDoubles(opcode)) return fail("it doesn't work with 64 bit numbers");
  if (signature.bits != 0 && BitsOf(type) != signature.bits) return fail(std::format("it only works with {} bit numbers", signature.bits));

  uint32_t width = 1;
  for (size_t i = 0; i < operands.size(); ++i) {
    const auto count = static_cast<uint32_t>(operands[i]->components.size());
    if (!IsScalar(signature.operands[i]))
      width = std::max(width, count);
    else if (count != 1)
      return fail(std::format("operand {} has {} components, not one", i, count));
  }
  if (width > 4) return fail("a value has more than 4 components");
  for (const auto& operand : operands) {
    const size_t count = operand->components.size();
    if (count != width && count != 1) return fail(std::format("its operands have {} and {} components", count, width));
  }
  if (signature.takes == kVector && width == 1) return fail("its operands have one component, not a vector's");
  if (signature.takes != 0 && signature.takes != kVector && signature.takes != width) return fail(std::format("its operands have {} components, not {}", width, signature.takes));
  if (signature.result == '2' && width != 1) return fail("it has two results, so its operands have one component");
  if (IsDerivative(opcode) && !program.IsPixelShader()) return fail("only a pixel shader has derivatives");
  if (opcode == SpvOpGroupNonUniformBroadcast || opcode == SpvOpGroupNonUniformQuadBroadcast || opcode == SpvOpGroupNonUniformQuadSwap) {
    // The program doesn't have the recipe's own constants yet.
    const auto index = value.operands[1].constant ? ResolveConstantValues(*value.operands[1].constant, ctx.execution.variables)->at(0) : program.ConstantValue(operands[1]->components[0]);
    const bool is_swap = opcode == SpvOpGroupNonUniformQuadSwap;
    if (!index && !operands[1]->constant && (is_swap || (program.MajorVersion() == 1 && program.MinorVersion() < 5))) return fail(is_swap ? "operand 1 isn't a constant" : "operand 1 isn't a constant, which it has to be before SPIR-V 1.5");
    const double most = is_swap ? 2.0 : 3.0;
    if (index && opcode != SpvOpGroupNonUniformBroadcast && (*index < 0.0 || *index > most)) return fail(std::format("operand 1 is {}, not 0 to {}", *index, most));
  }

  uint32_t result = scalar;
  if (signature.result != '=' && signature.result != '2') {
    ComponentType wanted = ComponentType::I1;
    if (signature.result == 'U') wanted = ComponentType::U32;
    if (signature.result == 'F') wanted = ComponentType::F32;
    if (signature.result == 'D') wanted = ComponentType::F64;
    if (NeedsType(signature.result)) {
      wanted = *value.result_component_type;
      if (!IsOfKind(wanted, signature.result)) return fail("its type doesn't fit");
    }
    if (opcode == SpvOpBitcast && BitsOf(wanted) != BitsOf(type)) return fail("its type has another size");
    if ((opcode == SpvOpUConvert || opcode == SpvOpSConvert || opcode == SpvOpFConvert) && BitsOf(wanted) == BitsOf(type)) return fail("its type has the same size");
    const auto added = FindOrAddType(program, wanted);
    if (!added) return fail(added.error());
    result = *added;
    if (opcode == SpvOpBitcast && result == scalar) return operands[0].value();
  }

  std::vector<uint32_t> ids;
  if (info.IsOfGroup()) {
    program.AddCapability(CapabilityOfGroup(opcode));
    ids.push_back(program.AddConstant(program.AddType(SpvOpTypeInt, {32, 0}), SpvScopeSubgroup));
    if (info.HasGroupOperation()) ids.push_back(static_cast<uint32_t>(*value.group_operation));
  }
  for (size_t i = 0; i < operands.size(); ++i) ids.push_back(ComposeValue(*operands[i], IsScalar(signature.operands[i]) ? 1 : width, ctx));
  if (signature.result == '2') return EmitPair(opcode, std::move(ids), scalar, ctx);
  if (opcode >= SpvOpDPdxFine && opcode <= SpvOpFwidthCoarse) program.AddCapability(SpvCapabilityDerivativeControl);
  if (opcode == SpvOpSDot || opcode == SpvOpUDot) {
    ids.push_back(SpvPackedVectorFormatPackedVectorFormat4x8Bit);
    program.AddCapability(SpvCapabilityDotProduct);
    program.AddCapability(SpvCapabilityDotProductInput4x8BitPacked);
    if (program.MajorVersion() == 1 && program.MinorVersion() < 6) program.AddExtension("SPV_KHR_integer_dot_product");
  }
  const uint32_t id = program.Insert(ctx.before, opcode, program.AddVectorType(result, signature.gives != 0 ? signature.gives : width), std::move(ids), ctx.owner);
  return EmittedValue{.components = program.ComponentsOf(id), .scalar = result};
}

std::expected<EmittedValue, std::string> EmitWhole(const EmitOperand& value, const EmitContext& ctx) {
  if (!value.opcode.empty()) return EmitOp(value, ctx);
  if (!value.function_name.empty()) return EmitFunction(value, ctx);
  if (!value.handle.empty() || value.cbuffer_field) return EmitResource(value, ctx);
  if (!value.capture.empty()) return ctx.resolve(value.capture);
  if (!value.component_type) return std::unexpected("a constant that isn't an operand needs a component_type");
  const auto numbers = ResolveConstantValues(*value.constant, ctx.execution.variables);
  if (!numbers) return std::unexpected(numbers.error());
  const auto scalar = FindOrAddType(ctx.program, *value.component_type);
  if (!scalar) return std::unexpected(scalar.error());
  return MakeConstant(ctx.program, *numbers, *scalar);
}

std::expected<EmittedValue, std::string> Emit(const EmitOperand& value, const EmitContext& ctx) {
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

bool EmitHasEffect(const EmitOperand& value, const dxp::ValidationContext& context) {
  return FindEffect(value.opcode) != nullptr || context.output_writing_functions.contains(value.function_name) || std::ranges::any_of(value.operands, [&](const EmitOperand& operand) { return EmitHasEffect(operand, context); });
}

bool EmitHasValue(const EmitOperand& value, const dxp::ValidationContext& context) {
  if (!value.function_name.empty()) return !context.void_functions.contains(value.function_name);
  const Effect* effect = FindEffect(value.opcode);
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

std::expected<void, std::string> ValidateEmitOpcode(std::string_view op, size_t operands, bool typed, bool grouped) {
  size_t wanted = 0;
  bool needs_type = false;
  bool has_value = true;
  if (op == "saturate") {
    wanted = 1;
  } else if (op == "mad") {
    wanted = 3;
  } else if (const Group* group = FindGroup(op)) {
    wanted = group->operands;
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
    needs_type = NeedsType(signature->result);
  } else {
    return std::unexpected(std::format("'{}' can't be emitted", op));
  }
  if (operands != wanted) return std::unexpected(std::format("'{}' has {} operands, not {}", op, wanted, operands));
  if (typed != needs_type) return std::unexpected(std::format("'{}' {}", op, needs_type ? "needs a result_component_type" : has_value ? "has the type of its operands"
                                                                                                                                      : "has no result, so it has no type"));
  const InstructionInfo* info = FindInstructionInfo(op);
  const bool needs_group = info != nullptr && info->HasGroupOperation();
  if (grouped != needs_group) return std::unexpected(std::format("'{}' {} group_operation", op, needs_group ? "needs a" : "has no"));
  return {};
}

}  // namespace dxp::spirv::step::common
