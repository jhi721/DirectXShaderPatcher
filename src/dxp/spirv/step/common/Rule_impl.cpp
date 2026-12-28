#include "dxp/spirv/step/common/Rule_impl.hpp"

#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <format>
#include <unordered_set>
#include <utility>
#include <variant>

#include "dxp/spirv/InstructionInfo.hpp"
#include "dxp/spirv/ShaderProgram.hpp"
#include "dxp/spirv/step/common/Emit.hpp"
#include "dxp/spirv/step/common/Match.hpp"

namespace dxp::spirv::step {
namespace {

using Names = std::unordered_set<std::string>;

std::expected<double, std::string> ResolveNumber(const std::string& name, const std::unordered_map<std::string, PrimitiveValue>& variables) {
  const auto found = variables.find(name);
  if (found == variables.end()) return std::unexpected(std::format("the env variable '{}' isn't set", name));
  return std::visit([](const auto& value) { return static_cast<double>(value); }, found->second);
}

std::expected<void, std::string> ValidateConstant(const Constant& constant) {
  const auto* numbers = std::get_if<std::vector<Number>>(&constant);
  if (numbers != nullptr && (numbers->empty() || numbers->size() > 4)) return std::unexpected("a constant has 1 to 4 components");
  return {};
}

std::expected<void, std::string> AddCapture(const std::string& name, const ValidationContext& ctx, Names& captures) {
  if (name.empty()) return {};
  if (ctx.operand_captures.contains(name) || !captures.insert(name).second) {
    return std::unexpected(std::format("'{}' is captured twice (match_capture compares with a captured value)", name));
  }
  return {};
}

std::expected<void, std::string> ValidatePattern(const ValuePattern& pattern, const ValidationContext& ctx, Names& captures) {
  if (pattern.resource) {
    if (!pattern.op.empty() || pattern.constant || !pattern.operands.empty()) return std::unexpected("a pattern with a resource has no op, constant or operands");
    if (pattern.resource->offset) {
      if (auto valid = ValidateConstant(*pattern.resource->offset); !valid) return valid;
    }
    if (auto valid = common::ValidateMatchResource(*pattern.resource); !valid) return valid;
  }
  for (const auto& variable : {pattern.input, pattern.output}) {
    if (!variable) continue;
    if (!pattern.op.empty() || pattern.constant || pattern.resource || !pattern.operands.empty() || (pattern.input && pattern.output)) {
      return std::unexpected("a pattern with an input or an output has nothing else to match");
    }
    if (auto valid = common::ValidateMatchInterface(*variable); !valid) return valid;
  }
  if (pattern.group_operation && pattern.op.empty()) return std::unexpected("only an op can have a group_operation");
  if (!pattern.op.empty()) {
    if (pattern.constant) return std::unexpected(std::format("a pattern has either a constant or the op '{}'", pattern.op));
    if (auto valid = common::ValidateMatchOp(pattern.op, pattern.operands.size(), !pattern.capture.empty(), false, pattern.group_operation.has_value()); !valid) return valid;
  } else if (!pattern.operands.empty()) {
    return std::unexpected("a pattern with operands needs an op");
  }
  if (pattern.constant) {
    if (auto valid = ValidateConstant(*pattern.constant); !valid) return valid;
  }
  if (!pattern.match_capture.empty() && !captures.contains(pattern.match_capture) && !ctx.operand_captures.contains(pattern.match_capture)) {
    return std::unexpected(std::format("match_capture '{}' isn't captured before", pattern.match_capture));
  }
  if (auto added = AddCapture(pattern.capture, ctx, captures); !added) return added;
  for (const ValuePattern& operand : pattern.operands) {
    if (auto valid = ValidatePattern(operand, ctx, captures); !valid) return valid;
  }
  return {};
}

int CountKinds(const EmitValue& value) {
  return static_cast<int>(!value.op.empty()) + static_cast<int>(!value.function.empty()) + static_cast<int>(!value.capture.empty()) + static_cast<int>(value.constant.has_value()) + static_cast<int>(!value.resource.empty());
}

/// @brief Of an instruction or a function.
const std::string& NameOf(const EmitValue& value) { return value.op.empty() ? value.function : value.op; }

/// @brief `captures`: what it can name, with the earlier emits.
std::expected<void, std::string> ValidateEmit(const EmitValue& value, const ValidationContext& ctx, const Names& captures) {
  if (CountKinds(value) != 1) return std::unexpected("an emitted value needs one of op, function, capture, constant and resource");
  if (!value.op.empty()) {
    if (auto valid = common::ValidateEmitOp(value.op, value.operands.size(), value.type.has_value(), value.group_operation.has_value()); !valid) return valid;
  } else if (!value.function.empty()) {
    const auto params = ctx.template_params.find(value.function);
    if (params == ctx.template_params.end()) return std::unexpected(std::format("the function '{}' isn't declared before", value.function));
    if (params->second.size() != value.operands.size()) return std::unexpected(std::format("'{}' has {} parameters, not {}", value.function, params->second.size(), value.operands.size()));
  } else if (!value.operands.empty()) {
    return std::unexpected("an emitted value with operands needs an op or a function");
  }
  if (value.type && value.op.empty() && !value.constant) return std::unexpected("only an op or a constant can have a type");
  if (value.group_operation && value.op.empty()) return std::unexpected("only an op can have a group_operation");
  if (!value.resource.empty() && !ctx.handles.contains(value.resource)) return std::unexpected(std::format("the resource '{}' isn't added before", value.resource));
  if (!value.field.empty() && value.resource.empty()) return std::unexpected("a field needs the resource it is in");
  if (value.components.size() > 4 || value.components.find_first_not_of("xyzw") != std::string::npos) return std::unexpected("components are 1 to 4 of xyzw");
  if (!value.components.empty() && value.constant) return std::unexpected("a constant has no components to pick");
  if (!value.components.empty() && !common::EmitHasValue(value, ctx)) return std::unexpected(std::format("'{}' has no result, so it has no components to pick", NameOf(value)));
  if (!value.capture.empty() && !captures.contains(value.capture)) return std::unexpected(std::format("'{}' isn't captured or emitted before", value.capture));
  if (value.constant) {
    if (auto valid = ValidateConstant(*value.constant); !valid) return valid;
  }
  for (const EmitValue& operand : value.operands) {
    if (auto valid = ValidateEmit(operand, ctx, captures); !valid) return valid;
    if (!common::EmitHasValue(operand, ctx)) return std::unexpected(std::format("'{}' has no result, so it can't be an operand", NameOf(operand)));
  }
  return {};
}

/// @brief Whether a block can have something new next to the matched instruction: its label, phis and variables come first,
/// and its last instruction and a merge right before that stay the end.
std::expected<void, std::string> ValidatePlace(std::string_view op, RewriteKind rewrite_mode, bool replaces, bool has_effect) {
  const InstructionInfo* info = FindInstructionInfo(op);
  if (info == nullptr) return {};  // A group. It calculates a value.
  const bool ends = IsTerminator(info->opcode);
  const bool merges = info->opcode == SpvOpSelectionMerge || info->opcode == SpvOpLoopMerge;
  const bool begins = info->opcode == SpvOpLabel || info->opcode == SpvOpPhi || info->opcode == SpvOpVariable;
  if (rewrite_mode == RewriteKind::Before && begins) return std::unexpected(std::format("nothing can be inserted before '{}': a block begins with its label, phis and variables", op));
  if (rewrite_mode == RewriteKind::After && ends) return std::unexpected(std::format("nothing can be inserted after '{}': it ends its block", op));
  if (rewrite_mode == RewriteKind::After && merges) return std::unexpected(std::format("nothing can be inserted after '{}': its branch has to follow it", op));
  if (rewrite_mode != RewriteKind::Replace || !has_effect || info->operands.contains('r')) return {};
  if (replaces) return std::unexpected(std::format("a rule that replaces a value leaves '{}' in the shader, so its other instructions need rewrite_mode before or after", op));
  if (ends || merges) return std::unexpected(std::format("'{}' can't be replaced: a block has to keep its end", op));
  return {};
}

}  // namespace

bool IsEmpty(const EmitValue& value) {
  return CountKinds(value) == 0 && value.field.empty() && value.components.empty() && !value.type && !value.group_operation && value.operands.empty();
}

std::expected<std::vector<double>, std::string> ResolveConstant(const Constant& constant, const std::unordered_map<std::string, PrimitiveValue>& variables) {
  std::vector<double> values;
  const auto add = [&](const auto& number) -> std::expected<void, std::string> {
    if constexpr (std::is_same_v<std::decay_t<decltype(number)>, std::string>) {
      const auto value = ResolveNumber(number, variables);
      if (!value) return std::unexpected(value.error());
      values.push_back(*value);
    } else {
      values.push_back(number);
    }
    return {};
  };
  if (const auto* numbers = std::get_if<std::vector<Number>>(&constant)) {
    for (const Number& number : *numbers) {
      if (auto added = std::visit(add, number); !added) return std::unexpected(added.error());
    }
    return values;
  }
  if (const auto* name = std::get_if<std::string>(&constant)) {
    if (auto added = add(*name); !added) return std::unexpected(added.error());
  } else {
    values.push_back(std::get<double>(constant));
  }
  return values;
}

std::expected<void, std::string> ValidateRule(const Rule& rule, RewriteKind rewrite_mode, ValidationContext& ctx) {
  Names captures;
  const MatchPattern& match = rule.match;
  if (match.op.empty()) return std::unexpected("match needs an op");
  if (auto valid = common::ValidateMatchOp(match.op, match.operands.size(), !match.capture.empty(), true, match.group_operation.has_value()); !valid) return valid;
  if (auto added = AddCapture(match.capture, ctx, captures); !added) return added;
  for (const ValuePattern& operand : match.operands) {
    if (auto valid = ValidatePattern(operand, ctx, captures); !valid) return valid;
  }
  if (match.feeds && (match.feeds->components.empty() || match.feeds->components.find_first_not_of("xyzw") != std::string::npos)) {
    return std::unexpected("feeds: components are some of xyzw");
  }
  if (const InstructionInfo* info = FindInstructionInfo(match.op); match.feeds && info != nullptr && !info->operands.contains('r')) {
    return std::unexpected(std::format("'{}' has no value that feeds an output", match.op));
  }

  Names known = captures;  // With those of earlier steps, and the emits.
  known.insert(ctx.operand_captures.begin(), ctx.operand_captures.end());
  bool replaces = false;
  bool has_effect = false;
  for (const EmitPattern& emit : rule.emit) {
    if (auto valid = ValidateEmit(emit, ctx, known); !valid) return valid;
    has_effect |= common::EmitHasEffect(emit, ctx);
    if (!common::EmitHasValue(emit, ctx) && (!emit.name.empty() || !emit.replace_captured.empty())) {
      return std::unexpected(std::format("'{}' has no result, so it can't have a name or replace a value", NameOf(emit)));
    }
    if (!emit.replace_captured.empty()) {
      replaces = true;
      if (!captures.contains(emit.replace_captured)) return std::unexpected(std::format("replace_captured '{}' isn't captured by this rule", emit.replace_captured));
      if (match.feeds && emit.replace_captured != match.capture) return std::unexpected("with feeds only the capture of the matched instruction can be replaced");
    }
    if (!emit.name.empty() && !known.insert(emit.name).second) return std::unexpected(std::format("the name '{}' of an emit is taken", emit.name));
  }
  if (rewrite_mode != RewriteKind::None && !rule.emit.empty()) {
    if (!replaces && !has_effect) return std::unexpected("emit replaces nothing: one needs replace_captured");
    if (auto valid = ValidatePlace(match.op, rewrite_mode, replaces, has_effect); !valid) return valid;
  }
  ctx.operand_captures.insert(captures.begin(), captures.end());
  return {};
}

std::expected<void, std::string> ValidateFunction(const DeclareFunctionStep& step, ValidationContext& ctx) {
  Names known;
  for (const std::string& param : step.params) {
    if (param.empty() || !known.insert(param).second) return std::unexpected(std::format("the parameter '{}' has no name or a taken one", param));
  }
  bool has_effect = false;
  for (const EmitPattern& emit : step.emit) {
    if (auto valid = ValidateEmit(emit, ctx, known); !valid) return valid;
    if (!emit.replace_captured.empty()) return std::unexpected("a function can't replace anything");
    has_effect |= common::EmitHasEffect(emit, ctx);
    if (!common::EmitHasValue(emit, ctx)) {
      if (!emit.name.empty()) return std::unexpected(std::format("'{}' has no result, so it can't have a name or replace a value", NameOf(emit)));
      continue;
    }
    if (emit.name.empty() || !known.insert(emit.name).second) return std::unexpected(std::format("the emit '{}' has no name or a taken one", emit.name));
  }
  if (has_effect && IsEmpty(step.result)) {
    ctx.void_functions.insert(step.name);
  } else {
    if (auto valid = ValidateEmit(step.result, ctx, known); !valid) return std::unexpected("return: " + valid.error());
    if (!common::EmitHasValue(step.result, ctx)) return std::unexpected(std::format("return: '{}' has no result", NameOf(step.result)));
    has_effect |= common::EmitHasEffect(step.result, ctx);
  }
  if (has_effect) ctx.output_writing_functions.insert(step.name);
  ctx.template_params[step.name] = step.params;
  return {};
}

std::expected<void, std::string> ValidateFields(const EmitValue& value, const dxp::detail::CBufferLayouts& layouts) {
  if (!value.field.empty() && !value.resource.empty()) {
    const auto layout = layouts.find(value.resource);
    if (layout == layouts.end()) return std::unexpected(std::format("'{}' isn't a cbuffer that is added before", value.resource));
    if (layout->second.FindField(value.field) == nullptr) return std::unexpected(std::format("'{}' has no field '{}'", value.resource, value.field));
  }
  for (const EmitValue& operand : value.operands) {
    if (auto valid = ValidateFields(operand, layouts); !valid) return valid;
  }
  return {};
}

}  // namespace dxp::spirv::step
