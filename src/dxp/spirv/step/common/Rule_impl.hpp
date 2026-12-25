#pragma once

#include <expected>
#include <glaze/glaze.hpp>
#include <string>
#include <unordered_map>
#include <vector>

#include "dxp/CBufferLayout_impl.hpp"
#include "dxp/ExportTypes.hpp"
#include "dxp/spirv/step/common/Rule.hpp"
#include "dxp/ValidationContext.hpp"

namespace dxp::spirv::step {

/// @brief The numbers of a constant, with env variables looked up. An error names one that isn't set or isn't a number.
std::expected<std::vector<double>, std::string> ResolveConstant(const Constant& constant,
                                                                const std::unordered_map<std::string, PrimitiveValue>& variables);

/// @brief Checks everything about a rule that doesn't depend on the module, and registers its captures for later steps.
std::expected<void, std::string> ValidateRule(const Rule& rule, ValidationContext& ctx);

}  // namespace dxp::spirv::step

namespace glz {

template <>
struct meta<dxp::spirv::step::MatchKind> {
  using T = dxp::spirv::step::MatchKind;
  static constexpr auto value = enumerate("first", T::First, "last", T::Last, "match_all", T::MatchAll);
};

template <>
struct meta<dxp::spirv::step::ValuePattern> {
  using T = dxp::spirv::step::ValuePattern;
  static constexpr auto value = object("op", &T::op, "capture", &T::capture, "match_capture", &T::match_capture,
                                       "constant", &T::constant, "operands", &T::operands);
};

template <>
struct meta<dxp::spirv::step::EmitValue> {
  using T = dxp::spirv::step::EmitValue;
  static constexpr auto value = object("op", &T::op, "capture", &T::capture, "constant", &T::constant,
                                       "type", &T::type, "operands", &T::operands);
};

}  // namespace glz
