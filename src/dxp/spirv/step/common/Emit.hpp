#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "dxp/ExportTypes.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/spirv/ShaderProgram.hpp"
#include "dxp/spirv/step/common/Match.hpp"
#include "dxp/spirv/step/common/Rule.hpp"
#include "dxp/ValidationContext.hpp"

namespace dxp::spirv::step::common {

/// @brief A scalar or a vector, a component each. It has none for an instruction without a result.
struct EmittedValue {
  std::vector<Component> components;
  uint32_t scalar = 0;    ///< Its type.
  bool constant = false;  ///< Its components are constants of the module.
};

/// @brief What an entry of a rule made. A store and the like have instructions and no value, which isn't a failure.
struct EmitResult {
  std::optional<EmittedValue> value;
  std::vector<Instruction> instructions;  ///< Those inserted at `before`, in order. None for a value that is there already.
};

/// @brief What emission needs. It only adds instructions, `apply_rule` decides where and what they replace.
struct EmitContext {
  ExecutionContext& execution;  ///< For its env, resources and functions.
  ShaderProgram& program;
  uint32_t before = 0;  ///< New instructions go before this one.
  uint32_t owner = 0;   ///< See ShaderProgram::Insert.
  /// @brief A captured value, or one of an earlier emit.
  std::function<std::expected<EmittedValue, std::string>(const std::string& name)> resolve;
  /// @brief A captured pointer, image or sampler. Also what a value is loaded from can be asked by it.
  std::function<std::expected<Component, std::string>(const std::string& name)> resolve_pointer;
};

std::expected<EmitResult, std::string> EmitInstruction(const EmitPattern& pattern, const EmitContext& ctx);

/// @brief The value as one id, for use at `ctx.before`. A scalar is repeated for `width` components.
uint32_t ComposeValue(const EmittedValue& value, uint32_t width, const EmitContext& ctx);

/// @brief Whether a value or one of its operands does something besides making a value: it writes memory or an output,
/// orders or ends invocations. A rule with one doesn't have to replace anything.
bool EmitHasEffect(const EmitOperand& value, const dxp::ValidationContext& context);
/// @brief Whether a value itself is read from memory that a shader can write, so it depends on when that happens.
/// `captures`: those of the match, which are used before the ones of earlier steps.
bool EmitReadsWritable(const EmitOperand& value, const Captures& captures, const ExecutionContext& ctx);
/// @brief False for an instruction or a function without a result.
bool EmitHasValue(const EmitOperand& value, const dxp::ValidationContext& context);

/// @brief Checks a value with an `opcode`: that it can be emitted, and what it is given besides the values of its operands.
std::expected<void, std::string> ValidateEmitOpcode(const EmitOperand& value);

}  // namespace dxp::spirv::step::common
