#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace dxp::spirv {

/// @brief Added to the number of a GLSL.std.450 function, so it is named and matched like an instruction.
inline constexpr uint32_t kGlsl = 0x10000;

/// @brief What the module editor and the matcher need to know about one instruction.
struct InstructionInfo {
  enum Traits : std::uint8_t {
    kPure = 1,          ///< Only makes its result, so it can go when nothing uses that.
    kEach = 2 | kPure,  ///< Component i of the result is made of component i of the operands, or of scalars.
    kSwaps = 4,         ///< The first two operands can change places.
    kPair = 8 | kPure,  ///< The result is a structure of two results, each with as many components as the operands.
  };

  uint32_t opcode = 0;
  std::string_view name;  ///< The specification's without "Op", or "GLSL.<Function>".
  /// @brief The operand words: `t` the result type, `r` the result, `i` an id, `l` a literal. `?` after one: it can be
  /// missing. `*` after one: any number of them. A list that mixes literals and labels (OpSwitch) is all `l`.
  std::string_view operands;
  std::uint8_t traits = 0;

  [[nodiscard]] bool Is(Traits wanted) const { return (traits & wanted) == wanted; }

  /// @brief Whether it calculates from the values of a group of invocations: those that run it at the same time. So its place
  /// matters. Its first operand is the scope of the group.
  [[nodiscard]] bool IsOfGroup() const { return name.starts_with("GroupNonUniform"); }
  /// @brief Whether a literal after the scope says which of them: a GroupOperation.
  [[nodiscard]] bool HasGroupOperation() const { return IsOfGroup() && operands.starts_with("tril"); }
  /// @brief The first operand that a recipe names. A scope isn't one, as Vulkan has only one for groups.
  [[nodiscard]] uint32_t FirstOperand() const { return uint32_t{IsOfGroup()} + uint32_t{HasGroupOperation()}; }
};

/// @brief All known instructions, sorted by opcode: what graphics and compute shaders of Vulkan 1.4 are made of,
/// without vendor extensions. The rest of a module is passed through as it is.
std::span<const InstructionInfo> GetInstructionInfos();
/// @brief nullptr for an instruction that isn't known.
const InstructionInfo* FindInstructionInfo(uint32_t opcode);
const InstructionInfo* FindInstructionInfo(std::string_view name);

}  // namespace dxp::spirv
