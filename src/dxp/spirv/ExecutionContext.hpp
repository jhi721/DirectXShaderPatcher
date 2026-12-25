#pragma once

#include <any>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include <dxp/ExportTypes.hpp>
#include "dxp/Logging.hpp"
#include "dxp/spirv/ShaderProgram.hpp"
#include "dxp/VariableStore.hpp"

namespace dxp::spirv {

/// @brief A value a rule has named. Its instructions stay in the module until the recipe is done, also when replaced.
struct CapturedValue {
  std::vector<Component> components;
  bool ambiguous = false;  ///< The rule matched several times, with other values.
};

using CaptureStore = std::unordered_map<std::string, CapturedValue>;

/// @brief Unified execution context for SPIR-V recipe step execution.
struct ExecutionContext : VariableStore {
  ShaderProgram program;

  uint32_t major_version = 0;  ///< Of SPIR-V.
  uint32_t minor_version = 0;

  bool program_modified = false;

  CaptureStore captures;  ///< Of all steps so far.

  std::unordered_map<std::string, dxp::ResourceUsage> resource_exports;
  std::unordered_map<std::string, dxp::ImmediateValue> immediate_exports;
  std::unordered_map<std::string, dxp::ResourceBinding> resource_bindings;
  std::unordered_map<std::string, std::any> results;  ///< For dot-notation resolution.

  dxp::LogContext logger;
};

}  // namespace dxp::spirv
