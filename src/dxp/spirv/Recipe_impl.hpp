#pragma once

#include <dxp/spirv/Recipe.hpp>
#include <glaze/glaze.hpp>
#include "dxp/spirv/step/ApplyRuleStep_impl.hpp"
#include "dxp/spirv/step/CheckOpcodeCountStep_impl.hpp"
#include "dxp/spirv/step/CheckResourceCountStep_impl.hpp"
#include "dxp/spirv/step/CheckShaderVersionStep_impl.hpp"

namespace dxp::spirv {

/// @brief Variant type for all SPIR-V recipe step data types.
using StepDataVariant =
    std::variant<step::ApplyRuleData, step::CheckOpcodeCountData, step::CheckResourceCountData, step::CheckShaderVersionData>;

/// @brief Top-level SPIR-V recipe data structure.
struct RecipeData {
  uint32_t version = 1;
  std::unordered_map<std::string, PrimitiveValue> env;
  glz::generic meta;  ///< Opaque host metadata, reported verbatim (null = absent).
  std::vector<StepDataVariant> steps;
};

}  // namespace dxp::spirv

namespace glz {

template <>
struct meta<dxp::spirv::StepDataVariant> {
  using T = dxp::spirv::StepDataVariant;
  static constexpr auto ids = std::array<std::string_view, 4>{
      "apply_rule", "check_opcode_count", "check_resource_count", "check_shader_version"};
  static constexpr auto tag = std::string_view{"kind"};
  static_assert(std::size(ids) == std::variant_size_v<T>,
                "variant_ids count must match std::variant template parameter count");
};

template <>
struct meta<dxp::spirv::RecipeData> {
  using T = dxp::spirv::RecipeData;
  static constexpr auto value = object("version", &T::version, "env", &T::env, "meta", &T::meta, "steps", &T::steps);
  static constexpr auto validate = [](const dxp::spirv::RecipeData& self, std::string& error) {
    if (self.steps.empty()) {
      error = "recipe requires at least one step";
      return;
    }
  };
};

}  // namespace glz
