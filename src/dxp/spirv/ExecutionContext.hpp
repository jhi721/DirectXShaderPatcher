#pragma once

#include <any>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include <dxp/ExportTypes.hpp>
#include "dxp/Logging.hpp"
#include "dxp/spirv/ShaderProgram.hpp"
#include "dxp/spirv/step/DeclareFunctionStep.hpp"
#include "dxp/VariableStore.hpp"

namespace dxp::spirv {

/// @brief A value a rule has named. Its instructions stay in the module until the recipe is done, also when replaced.
struct CapturedValue {
  std::vector<Component> components;
  bool ambiguous = false;  ///< The rule matched several times, with other values.
};

/// @brief A variable that a recipe has added, or a built-in input the shader has already.
struct AddedResource {
  BindingClass binding_class = BindingClass::Unknown;
  uint32_t variable = 0;
  uint32_t type = 0;          ///< What the variable's pointer points to.
  uint32_t scalar = 0;        ///< The type of a texture's numbers.
  uint32_t coordinates = 0;   ///< How many a texture is sampled with.
  dxp::CBufferLayout layout;  ///< Its fields are the members of a cbuffer's structure.
};

/// @brief What a value is before it goes through calls, by the value: the same one in other functions.
using Aliases = std::map<Component, std::vector<Component>>;

using CaptureStore = std::unordered_map<std::string, CapturedValue>;

/// @brief Unified execution context for SPIR-V recipe step execution.
struct ExecutionContext : VariableStore {
  ShaderProgram program;

  uint32_t major_version = 0;  ///< Of SPIR-V.
  uint32_t minor_version = 0;

  bool program_modified = false;

  CaptureStore captures;                                                        ///< Of all steps so far.
  Aliases aliases;                                                              ///< Until the next change.
  std::unordered_map<std::string, AddedResource> resources;                     ///< By handle.
  std::unordered_map<std::string, const step::DeclareFunctionStep*> functions;  ///< Those whose step ran. The recipe has them.

  std::unordered_map<std::string, dxp::ResourceUsage> resource_exports;
  std::unordered_map<std::string, dxp::ImmediateValue> immediate_exports;
  std::unordered_map<std::string, dxp::ResourceBinding> resource_bindings;
  std::unordered_map<std::string, std::any> results;  ///< For dot-notation resolution.

  dxp::LogContext logger;
};

}  // namespace dxp::spirv
