#pragma once

#include <any>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <dxp/ExportTypes.hpp>
#include <dxp/sm6/ResourceTypes.hpp>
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

/// @brief A variable that a recipe has added, or an input or output the shader has already.
struct AddedResource {
  BindingClass binding_class = BindingClass::Unknown;
  uint32_t variable = 0;
  uint32_t storage = 0;        ///< Its storage class, which pointers to its parts need too.
  uint32_t type = 0;           ///< What the variable's pointer points to. Of an input or output: the value at `path`.
  std::vector<uint32_t> path;  ///< Where an input or output is in its variable: a member of gl_PerVertex, the first element of SampleMask. Empty for the whole one.
  bool own = false;            ///< The shader had the input or output before. It writes such an output itself; nothing writes an added one yet.

  // Textures and UAVs.
  std::optional<dxp::sm6::ResourceKind> kind;
  uint32_t scalar = 0;             ///< The type of their numbers. Raw and structured buffers consist of uints, so theirs are bitcast.
  uint32_t coordinates = 0;        ///< How many an image is read with, a layer included.
  bool writable = false;           ///< A UAV. Else a raw or structured buffer is NonWritable.
  uint32_t format = 0;             ///< The SpvImageFormat of a typed UAV.
  uint32_t format_components = 0;  ///< An ImageWrite needs at least so many.
  /// @brief In a module with the Vulkan memory model it isn't decorated with Coherent, which isn't allowed there. Then
  /// each access has to make itself available and visible.
  bool globally_coherent = false;
  /// @brief In bytes, of a structured buffer. Its structure has one member, a runtime array of arrays of uints, so
  /// {0, element, offset / 4} is a number. In a raw buffer {0, offset / 4} is.
  uint32_t stride = 0;

  dxp::CBufferLayout layout;  ///< Its fields are the members of a cbuffer's structure.
};

/// @brief What a rule has read back from an output.
struct OutputRead {
  std::string name;  ///< The handle or the capture.
  std::vector<Component> components;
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
  std::set<std::pair<uint32_t, uint32_t>> chosen_bindings;                      ///< Sets and bindings that DXP has chosen. Nothing else can share them.
  std::vector<OutputRead> output_reads;                                         ///< Of all rules. Something has to be written before them, which only the whole recipe tells.
  std::unordered_map<std::string, const step::DeclareFunctionStep*> functions;  ///< Those whose step ran. The recipe has them.

  std::unordered_map<std::string, dxp::ResourceUsage> resource_exports;
  std::unordered_map<std::string, dxp::ImmediateValue> immediate_exports;
  std::unordered_map<std::string, dxp::ResourceBinding> resource_bindings;
  std::unordered_map<std::string, std::any> results;  ///< For dot-notation resolution.

  dxp::LogContext logger;
};

}  // namespace dxp::spirv
