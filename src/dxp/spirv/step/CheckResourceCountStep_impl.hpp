#pragma once

#include <expected>
#include <string>

#include <dxp/spirv/step/CheckResourceCountStep.hpp>
#include <glaze/glaze.hpp>
#include "dxp/Condition_impl.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/StepResults.hpp"
#include "dxp/ValidationContext.hpp"

namespace dxp::spirv::step {

std::expected<dxp::CheckResourceCountResults, std::string> Execute(const CheckResourceCountStep& step, ExecutionContext& ctx);
std::expected<void, std::string> Validate(const CheckResourceCountStep& step, ValidationContext& ctx);
std::string DescribeOutcome(const CheckResourceCountStep& step, const dxp::CheckResourceCountResults& results, const ExecutionContext& ctx);

/// @brief YAML deserialization struct for CheckResourceCountStep.
struct CheckResourceCountData {
  std::string name;
  dxp::ConditionData condition;
  bool required = true;

  [[nodiscard]] auto Compile() const -> std::expected<CheckResourceCountStep, std::string> {
    return CheckResourceCountStep{.name = name, .required = required, .condition = condition.Compile()};
  }
};

}  // namespace dxp::spirv::step
