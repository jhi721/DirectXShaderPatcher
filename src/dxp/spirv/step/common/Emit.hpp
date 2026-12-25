#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "dxp/ExportTypes.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/spirv/ShaderProgram.hpp"
#include "dxp/spirv/step/common/Rule.hpp"

namespace dxp::spirv::step::common {

/// @brief A scalar or a vector, a component each.
struct EmittedValue {
  std::vector<Component> components;
  uint32_t scalar = 0;    ///< Its type.
  bool constant = false;  ///< Its components are constants of the module.
};

/// @brief What emission needs. It only adds instructions, `apply_rule` decides where and what they replace.
struct EmitContext {
  ExecutionContext& execution;  ///< For its env, resources and functions.
  ShaderProgram& program;
  uint32_t before = 0;  ///< New instructions go before this one.
  uint32_t owner = 0;   ///< See ShaderProgram::Insert.
  /// @brief A captured value, or one of an earlier emit.
  std::function<std::expected<EmittedValue, std::string>(const std::string& name)> resolve;
};

std::expected<EmittedValue, std::string> Emit(const EmitValue& value, const EmitContext& ctx);

/// @brief The value as one id, for use at `ctx.before`. A scalar is repeated for `width` components.
uint32_t ComposeValue(const EmittedValue& value, uint32_t width, const EmitContext& ctx);

/// @brief Checks an `op` that can be emitted and its number of operands.
std::expected<void, std::string> ValidateEmitOp(std::string_view op, size_t operands, bool typed);

}  // namespace dxp::spirv::step::common
