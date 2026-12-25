#include "dxp/spirv/step/common/Rule_impl.hpp"

#include <algorithm>
#include <format>
#include <unordered_set>
#include <utility>
#include <variant>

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
  if (!pattern.op.empty()) {
    if (pattern.constant) return std::unexpected(std::format("a pattern has either a constant or the op '{}'", pattern.op));
    if (auto valid = common::ValidateMatchOp(pattern.op, pattern.operands.size(), !pattern.capture.empty(), false); !valid) return valid;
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

/// @brief For EmitValue and EmitPattern.
template <typename Value>
std::expected<void, std::string> ValidateEmit(const Value& value, const ValidationContext& ctx, const Names& captures, const Names& emits) {
  const int kinds = static_cast<int>(!value.op.empty()) + static_cast<int>(!value.capture.empty()) + static_cast<int>(value.constant.has_value());
  if (kinds != 1) return std::unexpected("an emitted value needs one of op, capture and constant");
  if (!value.op.empty()) {
    if (auto valid = common::ValidateEmitOp(value.op, value.operands.size(), value.type.has_value()); !valid) return valid;
  } else if (!value.operands.empty()) {
    return std::unexpected("an emitted value with operands needs an op");
  }
  if (!value.capture.empty()) {
    if (value.type) return std::unexpected("a captured value has its own type");
    if (!captures.contains(value.capture) && !emits.contains(value.capture) && !ctx.operand_captures.contains(value.capture)) {
      return std::unexpected(std::format("'{}' isn't captured or emitted before", value.capture));
    }
  }
  if (value.constant) {
    if (auto valid = ValidateConstant(*value.constant); !valid) return valid;
  }
  for (const EmitValue& operand : value.operands) {
    if (auto valid = ValidateEmit(operand, ctx, captures, emits); !valid) return valid;
  }
  return {};
}

}  // namespace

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

std::expected<void, std::string> ValidateRule(const Rule& rule, ValidationContext& ctx) {
  Names captures;
  const MatchPattern& match = rule.match;
  if (match.op.empty()) return std::unexpected("match needs an op");
  if (auto valid = common::ValidateMatchOp(match.op, match.operands.size(), !match.capture.empty(), true); !valid) return valid;
  if (auto added = AddCapture(match.capture, ctx, captures); !added) return added;
  for (const ValuePattern& operand : match.operands) {
    if (auto valid = ValidatePattern(operand, ctx, captures); !valid) return valid;
  }
  if (match.feeds && (match.feeds->components.empty() || match.feeds->components.find_first_not_of("xyzw") != std::string::npos)) {
    return std::unexpected("feeds: components are some of xyzw");
  }

  Names emits;
  bool replaces = false;
  for (const EmitPattern& emit : rule.emit) {
    if (auto valid = ValidateEmit(emit, ctx, captures, emits); !valid) return valid;
    if (!emit.replace_captured.empty()) {
      replaces = true;
      if (!captures.contains(emit.replace_captured)) return std::unexpected(std::format("replace_captured '{}' isn't captured by this rule", emit.replace_captured));
      if (match.feeds && emit.replace_captured != match.capture) return std::unexpected("with feeds only the capture of the matched instruction can be replaced");
    }
    if (emit.name.empty()) continue;
    if (captures.contains(emit.name) || ctx.operand_captures.contains(emit.name) || !emits.insert(emit.name).second) {
      return std::unexpected(std::format("the name '{}' of an emit is taken", emit.name));
    }
  }
  if (!rule.emit.empty() && !replaces) return std::unexpected("emit replaces nothing: one needs replace_captured");
  ctx.operand_captures.insert(captures.begin(), captures.end());
  return {};
}

}  // namespace dxp::spirv::step
