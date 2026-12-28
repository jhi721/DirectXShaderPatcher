#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "dxp/ExportTypes.hpp"
#include "dxp/sm6/ResourceTypes.hpp"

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

/// @brief Of which pixels or threads of its group an instruction like GroupNonUniformIAdd takes the values. The active ones:
enum class GroupOperation : std::uint8_t {
  Reduce,         ///< All of them.
  InclusiveScan,  ///< Those before this one, and this one.
  ExclusiveScan,  ///< Those before this one.
};

/// @brief A number, or the name of an env variable that has it.
using Number = std::variant<std::string, double>;
/// @brief One number for all components, or one for each.
using Constant = std::variant<std::string, double, std::vector<Number>>;

/// @brief What the shader reads from a descriptor, or a pointer to it.
///
/// `set` and `binding` are 0 when they are left out and nothing below `offset` is asked for. Else any fits.
struct ResourcePattern {
  std::optional<uint32_t> set;
  std::optional<uint32_t> binding;
  /// @brief For a value of a buffer, where it is in bytes: one for all components, or one for each.
  std::optional<Constant> offset;
  std::optional<dxp::sm6::ResourceClass> resource_class;  ///< A combined image and sampler is an SRV and a Sampler.
  std::optional<dxp::sm6::ResourceKind> resource_kind;    ///< The same: it is its texture's kind and a Sampler.
  std::optional<dxp::ComponentType> element_type;         ///< Of an image.
  std::optional<uint32_t> stride;                         ///< Of a structured buffer.
  std::optional<std::string> resource_name;               ///< The variable's, or that of a buffer's type.
  std::optional<std::string> resource_name_like;          ///< A POSIX extended regular expression, as in SM6. It fits a part of the name.
};

/// @brief An input or output of the shader, or a pointer to it. Without any field it is any of them.
struct InterfacePattern {
  std::optional<uint32_t> location;
  std::string built_in;                               ///< The specification's name, like FragCoord. Also for a member of gl_PerVertex.
  std::string components;                             ///< Some of xyzw: one for all components, or one for each. For a pointer all have to be behind it.
  std::optional<dxp::InterpolationMode> interp_mode;  ///< Of a pixel shader's input.
};

/// @brief A value to match. An empty pattern matches anything.
///
/// Values are followed to where they are calculated: through copies, vectors that are taken apart and put together, and
/// variables. So a pattern doesn't say how wide a value is, nor how its components travel.
struct ValuePattern {
  /// @brief A SPIR-V instruction without its "Op" ("FMul"), a function of GLSL.std.450 ("GLSL.Exp2"), or a group of
  /// instructions that compilers use for the same: "saturate" (operand: the value), "mad" (a, b, c), "constant" (any).
  std::string op;
  /// @brief Of the op. Without it any matches.
  std::optional<GroupOperation> group_operation;
  std::string capture;        ///< Names the value, for later steps too.
  std::string match_capture;  ///< It has to be this captured value.
  std::optional<Constant> constant;
  std::optional<ResourcePattern> resource;  ///< An image, a sampler, or a value of a buffer.
  std::optional<InterfacePattern> input;
  std::optional<InterfacePattern> output;  ///< Mostly the pointer of a Store.
  std::vector<ValuePattern> operands;      ///< The first ones of the instruction. Two that can change places match either way.
};

/// @brief Restricts a match to what gets into an output of a pixel shader without another calculation in between.
struct FeedsPattern {
  uint32_t output = 0;              ///< Its location.
  std::string components = "xyzw";  ///< Those that count. With an emit only their way to the output changes.
};

/// @brief The instruction a rule matches.
struct MatchPattern {
  std::string op;  ///< As in ValuePattern, without "constant".
  std::optional<GroupOperation> group_operation;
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
  /// @brief Of an op that has one, which needs it.
  std::optional<GroupOperation> group_operation;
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
