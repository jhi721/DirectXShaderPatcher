#pragma once

#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "dxp/ExportTypes.hpp"
#include "dxp/sm6/ResourceTypes.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/spirv/step/common/OutputFlow.hpp"
#include "dxp/spirv/step/common/Rule.hpp"

namespace dxp::spirv::step::common {

/// @brief Values by capture name, a component each.
using Captures = std::map<std::string, std::vector<Component>>;

struct MatchResult {
  uint32_t root = 0;            ///< The instruction.
  std::vector<uint32_t> calls;  ///< As Component::calls. Empty also when it matches in any call.
  std::vector<uint32_t> lanes;  ///< The matched components of its result: with `feeds` only those that get there.
  Captures captures;
  /// @brief By capture name, the opcode of the instruction whose operand it is. For an image that is put together with a
  /// sampler it is what reads both. 0 for the result of the matched instruction.
  std::map<std::string, uint32_t> readers;
};

/// @brief What matching reads. It doesn't publish captures or change the module.
struct MatchContext {
  const ShaderProgram& program;
  const std::unordered_map<std::string, PrimitiveValue>& variables;
  const CaptureStore& captures;        ///< Of earlier steps.
  Aliases& aliases;                    ///< Gets those of the values that were looked at.
  const OutputFlow* output = nullptr;  ///< For a pattern with `feeds`.
};

/// @brief All matches in the order of the module.
std::expected<std::vector<MatchResult>, std::string> CollectMatches(const InstructionPattern& pattern, const MatchContext& ctx);

/// @brief What D3D would call a descriptor.
struct ResourceInfo {
  dxp::sm6::ResourceClass resource_class = dxp::sm6::ResourceClass::SRV;
  /// @brief An array of uints is a RawBuffer, though it can also be a StructuredBuffer<uint>, or any of DXVK 2. Invalid for
  /// an input attachment, which D3D doesn't have.
  dxp::sm6::ResourceKind kind = dxp::sm6::ResourceKind::Invalid;
  bool combined = false;                                          ///< An image with its sampler.
  dxp::ComponentType element_type = dxp::ComponentType::Invalid;  ///< Of an image.
  uint32_t format = 0;                                            ///< Of an image: SpvImageFormat, 0 when it isn't known.
  std::optional<uint32_t> stride;                                 ///< Of a buffer that is one array.
  uint32_t type = 0;                                              ///< Behind the variable's pointer and arrays.
};

/// @brief nullopt when it isn't a descriptor of a known type.
std::optional<ResourceInfo> DescribeResource(const ShaderProgram& program, const Instruction& variable);

/// @brief The part of an input or output variable that a value is read from, or that a pointer points to.
struct InterfacePart {
  uint32_t variable = 0;
  bool output = false;
  bool loaded = false;               ///< False for a pointer.
  std::string_view built_in;         ///< The specification's name, empty for others.
  std::optional<uint32_t> location;  ///< The first one. Unset for a built-in, and when it isn't known.
  uint32_t locations = 1;
  std::optional<uint32_t> component;  ///< The first one, unset when it isn't known.
  uint32_t components = 1;
  std::optional<dxp::InterpolationMode> interpolation;  ///< Of an input that D3D has one for, if this is a pixel shader.
};

/// @brief nullopt for what isn't an input or output.
std::optional<InterfacePart> FindInterface(const ShaderProgram& program, const Component& component);

/// @brief Checks what a pattern asks of a descriptor.
std::expected<void, std::string> ValidateMatchResource(const ResourcePattern& pattern);

/// @brief Checks what a pattern asks of an input or output.
std::expected<void, std::string> ValidateMatchInterface(const InterfacePattern& pattern);

/// @brief Checks an `opcode` and its number of operands. `root`: for the instruction of a rule.
std::expected<void, std::string> ValidateMatchOpcode(std::string_view op, size_t operands, bool captured, bool root, bool grouped);

}  // namespace dxp::spirv::step::common
