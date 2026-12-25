#pragma once

#include <expected>
#include <string>
#include <vector>

#include <dxp/spirv/step/CheckOpcodeCountStep.hpp>
#include <glaze/glaze.hpp>
#include "dxp/Condition_impl.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/StepResults.hpp"
#include "dxp/ValidationContext.hpp"

namespace dxp::spirv::step {

std::expected<dxp::CheckOpcodeCountResults, std::string> Execute(const CheckOpcodeCountStep& step, ExecutionContext& ctx);
std::expected<void, std::string> Validate(const CheckOpcodeCountStep& step, ValidationContext& ctx);
std::string DescribeOutcome(const CheckOpcodeCountStep& step, const dxp::CheckOpcodeCountResults& results, const ExecutionContext& ctx);

/// @brief YAML deserialization struct for CheckOpcodeCountStep.
struct CheckOpcodeCountData {
  std::string name;
  std::vector<std::string> opcodes;
  dxp::ConditionData condition;
  bool required = true;

  [[nodiscard]] auto Compile() const -> std::expected<CheckOpcodeCountStep, std::string> {
    return CheckOpcodeCountStep{.name = name, .opcodes = opcodes, .required = required, .condition = condition.Compile()};
  }
};

}  // namespace dxp::spirv::step
