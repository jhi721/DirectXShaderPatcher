#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "dxp/ExportTypes.hpp"

namespace dxp::spirv::step {

/// @brief Which matches a rule is applied to, in the order of the module.
enum class MatchKind : std::uint8_t {
  First,
  Last,
  MatchAll,
};

/// @brief What a rule does with its `emit`. As in the other backends, without `replace_range`: a pattern is one calculation,
/// not a range of instructions.
enum class RewriteKind : std::uint8_t {
  None,     ///< It only finds and captures.
  Replace,  ///< New values go where they replace others. Instructions with an effect go after the matched one, or take the
            ///< place of one without a result.
  Before,   ///< Everything goes right before the matched instruction.
  After,    ///< Everything goes right after it.
};

/// @brief A number, or the name of an env variable that has it.
using Number = std::variant<std::string, double>;
/// @brief One number for all components, or one for each.
using Constant = std::variant<std::string, double, std::vector<Number>>;

/// @brief What the shader reads from a descriptor.
struct ResourcePattern {
  uint32_t set = 0;
  uint32_t binding = 0;
  /// @brief For a value of a buffer, where it is in bytes: one for all components, or one for each.
  std::optional<Constant> offset;
};

/// @brief A value to match. An empty pattern matches anything.
///
/// Values are followed to where they are calculated: through copies, vectors that are taken apart and put together, and
/// variables. So a pattern doesn't say how wide a value is, nor how its components travel.
struct ValuePattern {
  /// @brief A SPIR-V instruction without its "Op" ("FMul"), a function of GLSL.std.450 ("GLSL.Exp2"), or a group of
  /// instructions that compilers use for the same: "saturate" (operand: the value), "mad" (a, b, c), "constant" (any).
  std::string op;
  std::string capture;        ///< Names the value, for later steps too.
  std::string match_capture;  ///< It has to be this captured value.
  std::optional<Constant> constant;
  std::optional<ResourcePattern> resource;  ///< An image, a sampler, or a value of a buffer.
  std::vector<ValuePattern> operands;       ///< The first ones of the instruction. Two that can change places match either way.
};

/// @brief Restricts a match to what gets into an output of a pixel shader without another calculation in between.
struct FeedsPattern {
  uint32_t output = 0;              ///< Its location.
  std::string components = "xyzw";  ///< Those that count. With an emit only their way to the output changes.
};

/// @brief The instruction a rule matches.
struct MatchPattern {
  std::string op;  ///< As in ValuePattern, without "constant".
  std::string capture;
  std::vector<ValuePattern> operands;
  std::optional<FeedsPattern> feeds;
  std::optional<bool> entry_point;  ///< True: only in the function that the shader starts and ends in. False: only in those it calls.
};

/// @brief A value to make: one of `op`, `function`, `capture`, `constant` and `resource`.
struct EmitValue {
  std::string op;        ///< As in ValuePattern, of those that calculate a number, and a few that read a texture.
  std::string function;  ///< Declared by an earlier step.
  std::string capture;   ///< A captured value, or the name of an earlier emit of the rule.
  std::optional<Constant> constant;
  std::string resource;                    ///< The handle of an added input or cbuffer, or of a texture or sampler as an operand.
  std::string field;                       ///< Of the cbuffer.
  std::string components;                  ///< Only these of the value, some of xyzw in any order.
  std::optional<dxp::ComponentType> type;  ///< Of the result. Only for conversions, which need it, and lone constants.
  std::vector<EmitValue> operands;         ///< All of them. A scalar is used for every component of a vector.
};

/// @brief A value to make, that can have a name and replace another.
struct EmitPattern : EmitValue {
  std::string name;
  std::string replace_captured;  ///< Everything that uses this captured value gets the new one.
};

/// @brief A rule without `emit` only finds and captures.
struct Rule {
  MatchPattern match;
  std::vector<EmitPattern> emit;
};

}  // namespace dxp::spirv::step
