#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "dxp/Condition.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::spirv::step {

/// @brief Counts the descriptors the module declares. An array counts once, a combined image and sampler as a texture.
/// Buffers that can only be read are textures too, as in D3D.
struct CheckResourceCountStep {
  static constexpr std::string_view kind = "check_resource_count";
  using Results = dxp::CheckResourceCountResults;
  std::string name;
  bool required = true;
  std::optional<ConditionNode> condition;
};

}  // namespace dxp::spirv::step
