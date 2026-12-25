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

/// @brief A number, or the name of an env variable that has it.
using Number = std::variant<std::string, double>;
/// @brief One number for all components, or one for each.
using Constant = std::variant<std::string, double, std::vector<Number>>;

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
  std::vector<ValuePattern> operands;  ///< The first ones of the instruction. Two that can change places match either way.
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
};

/// @brief A value to make: one of `op`, `capture` and `constant`.
struct EmitValue {
  std::string op;       ///< As in ValuePattern, of those that calculate a number.
  std::string capture;  ///< A captured value, or the name of an earlier emit of the rule.
  std::optional<Constant> constant;
  std::optional<dxp::ComponentType> type;  ///< Of the result. Only for conversions, which need it, and lone constants.
  std::vector<EmitValue> operands;         ///< All of them. A scalar is used for every component of a vector.
};

/// @brief A value to make, that can have a name and replace another.
struct EmitPattern {
  std::string name;
  std::string op;
  std::string capture;
  std::optional<Constant> constant;
  std::optional<dxp::ComponentType> type;
  std::vector<EmitValue> operands;
  std::string replace_captured;  ///< Everything that uses this captured value gets the new one.
};

/// @brief A rule without `emit` only finds and captures.
struct Rule {
  MatchPattern match;
  std::vector<EmitPattern> emit;
};

}  // namespace dxp::spirv::step
