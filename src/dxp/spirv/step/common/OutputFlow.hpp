#pragma once

#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "dxp/spirv/ShaderProgram.hpp"
#include "dxp/spirv/step/common/Rule.hpp"

namespace dxp::spirv::step::common {

/// @brief What gets into an output of a pixel shader without another calculation in between, and how.
struct OutputFlow {
  /// @brief A component that a store puts into the output.
  struct Sink {
    uint32_t store = 0;
    Component source;  ///< Of the stored value.
  };

  std::vector<Sink> sinks;
  /// @brief The traced values, by the ways they take: those with a Merge come together from others.
  std::map<Component, std::optional<Merge>> values;
};

std::expected<OutputFlow, std::string> FindOutputFlow(const ShaderProgram& program, const FeedsPattern& pattern);

/// @brief Lets the output get other values. Only its own way changes: what else uses the old ones, other components of
/// the output included, keeps them. `replaced` has the new component for each traced one.
void RedirectOutput(ShaderProgram& program, const OutputFlow& flow, const std::map<Component, Component>& replaced);

}  // namespace dxp::spirv::step::common
