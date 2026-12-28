#pragma once

#include <expected>
#include <glaze/glaze.hpp>
#include <string>
#include <unordered_map>
#include <vector>

#include "dxp/CBufferLayout_impl.hpp"
#include "dxp/ExportTypes.hpp"
#include "dxp/ExportTypes_impl.hpp"
#include "dxp/sm6/ResourceTypes_impl.hpp"
#include "dxp/spirv/step/common/Rule.hpp"
#include "dxp/spirv/step/DeclareFunctionStep.hpp"
#include "dxp/ValidationContext.hpp"

namespace dxp::spirv::step {

/// @brief The numbers of a constant, with env variables looked up. An error names one that isn't set or isn't a number.
std::expected<std::vector<double>, std::string> ResolveConstant(const Constant& constant,
                                                                const std::unordered_map<std::string, PrimitiveValue>& variables);

/// @brief Whether nothing is asked for, as for the `return` of a function that has none.
bool IsEmpty(const EmitValue& value);

/// @brief Checks everything about a rule that doesn't depend on the module, and registers its captures for later steps.
std::expected<void, std::string> ValidateRule(const Rule& rule, RewriteKind rewrite_mode, ValidationContext& ctx);
std::expected<void, std::string> ValidateFunction(const DeclareFunctionStep& step, ValidationContext& ctx);

/// @brief Checks the cbuffers and fields that a value and its operands name.
std::expected<void, std::string> ValidateFields(const EmitValue& value, const dxp::detail::CBufferLayouts& layouts);

}  // namespace dxp::spirv::step

namespace glz {

template <>
struct meta<dxp::spirv::step::RewriteKind> {
  using T = dxp::spirv::step::RewriteKind;
  static constexpr auto value = enumerate("none", T::None, "replace", T::Replace, "before", T::Before, "after", T::After);
};

template <>
struct meta<dxp::spirv::step::MatchKind> {
  using T = dxp::spirv::step::MatchKind;
  static constexpr auto value = enumerate("first", T::First, "last", T::Last, "match_all", T::MatchAll);
};

template <>
struct meta<dxp::spirv::step::GroupOperation> {
  using T = dxp::spirv::step::GroupOperation;
  static constexpr auto value = enumerate("reduce", T::Reduce, "inclusive_scan", T::InclusiveScan, "exclusive_scan", T::ExclusiveScan);
};

template <>
struct meta<dxp::spirv::step::ValuePattern> {
  using T = dxp::spirv::step::ValuePattern;
  static constexpr auto value = object("op", &T::op, "group_operation", &T::group_operation, "capture", &T::capture, "match_capture", &T::match_capture,
                                       "constant", &T::constant, "resource", &T::resource, "input", &T::input,
                                       "output", &T::output, "operands", &T::operands);
};

template <>
struct meta<dxp::spirv::step::EmitPattern> {
  using T = dxp::spirv::step::EmitPattern;
  static constexpr auto value = object("name", &T::name, "op", &T::op, "function", &T::function, "capture", &T::capture,
                                       "constant", &T::constant, "resource", &T::resource, "field", &T::field,
                                       "components", &T::components, "type", &T::type, "group_operation", &T::group_operation, "operands", &T::operands,
                                       "replace_captured", &T::replace_captured);
};

template <>
struct meta<dxp::spirv::step::EmitValue> {
  using T = dxp::spirv::step::EmitValue;
  static constexpr auto value = object("op", &T::op, "function", &T::function, "capture", &T::capture,
                                       "constant", &T::constant, "resource", &T::resource, "field", &T::field,
                                       "components", &T::components, "type", &T::type, "group_operation", &T::group_operation, "operands", &T::operands);
};

}  // namespace glz
