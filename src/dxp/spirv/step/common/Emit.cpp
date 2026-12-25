#include "dxp/spirv/step/common/Emit.hpp"

#include <spirv/unified1/GLSL.std.450.h>
#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <format>
#include <iterator>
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

std::expected<EmittedValue, std::string> EmitOp(const EmitValue& value, const EmitContext& ctx) {
  // As D3D's: NaN becomes 0.
  if (value.op == "saturate") return EmitOp(MakeOp("GLSL.NClamp", {value.operands[0], MakeNumber(0.0), MakeNumber(1.0)}), ctx);
  if (value.op == "mad") return EmitOp(MakeOp("FAdd", {MakeOp("FMul", {value.operands[0], value.operands[1]}), value.operands[2]}), ctx);

  ShaderProgram& program = ctx.program;
  const Signature& signature = *FindSignature(value.op);
  const uint32_t opcode = FindInstructionInfo(value.op)->opcode;
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("can't emit '{}': {}", value.op, reason)); };

  // The type comes from the operands that have one, constants get it.
  const size_t typed = opcode == SpvOpSelect ? 1 : 0;
  std::vector<std::optional<EmittedValue>> operands(value.operands.size());
  uint32_t scalar = 0;
  for (size_t i = 0; i < operands.size(); ++i) {
    if (value.operands[i].constant && !value.operands[i].type) continue;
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
    const auto numbers = ResolveConstant(*value.operands[i].constant, ctx.variables);
    if (!numbers) return fail(numbers.error());
    operands[i] = MakeConstant(program, *numbers, scalar);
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

}  // namespace

std::expected<EmittedValue, std::string> Emit(const EmitValue& value, const EmitContext& ctx) {
  if (!value.op.empty()) return EmitOp(value, ctx);
  if (!value.capture.empty()) return ctx.resolve(value.capture);
  if (!value.type) return std::unexpected("a constant that isn't an operand needs a type");
  const auto numbers = ResolveConstant(*value.constant, ctx.variables);
  if (!numbers) return std::unexpected(numbers.error());
  const auto scalar = FindOrAddType(ctx.program, *value.type);
  if (!scalar) return std::unexpected(scalar.error());
  return MakeConstant(ctx.program, *numbers, *scalar);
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
  if (op == "saturate") {
    wanted = 1;
  } else if (op == "mad") {
    wanted = 3;
  } else if (const Signature* signature = FindSignature(op)) {
    wanted = signature->operands.size();
    needs_type = signature->result != '=' && signature->result != 'b';
  } else {
    return std::unexpected(std::format("'{}' can't be emitted", op));
  }
  if (operands != wanted) return std::unexpected(std::format("'{}' has {} operands, not {}", op, wanted, operands));
  if (typed != needs_type) return std::unexpected(std::format("'{}' {}", op, needs_type ? "needs a type" : "has the type of its operands"));
  return {};
}

}  // namespace dxp::spirv::step::common
