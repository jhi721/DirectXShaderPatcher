#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dxp/Condition.hpp"
#include "dxp/spirv/step/common/Rule.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::spirv::step {

/// @brief Step that names a calculation for later emits. Its instructions go where an emit calls it, so its parameters
/// have no types: it works on whatever numbers and vectors it gets.
struct DeclareFunctionStep {
  static constexpr std::string_view kind = "declare_function";
  using Results = dxp::DeclareFunctionResults;
  std::string name;
  bool required = true;
  std::optional<ConditionNode> condition;
  std::vector<std::string> params;
  std::vector<EmitPattern> emits;  ///< Without `replace_captured`.
  EmitOperand return_value;        ///< `return` in YAML.
};

}  // namespace dxp::spirv::step
