#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include <dxp/spirv/step/AddResourceStep.hpp>
#include <glaze/glaze.hpp>
#include "dxp/CBufferLayout_impl.hpp"
#include "dxp/Condition_impl.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/StepResults.hpp"
#include "dxp/ValidationContext.hpp"

namespace dxp::spirv::step {

std::expected<dxp::AddResourceResults, std::string> Execute(const AddResourceStep& step, ExecutionContext& ctx);
std::expected<void, std::string> Validate(const AddResourceStep& step, ValidationContext& ctx);
std::string DescribeOutcome(const AddResourceStep& step, const dxp::AddResourceResults& results, const ExecutionContext& ctx);

/// @brief The step's descriptors, without its inputs.
std::vector<dxp::ResourceDeclaration> Declarations(const AddResourceStep& step);
/// @brief Registers this step's cbuffer layouts for the fields that later steps read.
std::expected<void, std::string> ResolveCBufferReferences(const AddResourceStep& step, dxp::detail::CBufferLayouts& layouts);

/// @brief YAML deserialization struct for AddResourceStep.
struct AddResourceData {
  struct Texture {
    std::string handle;
    AddResourceStep::Index set = 0U;
    std::optional<AddResourceStep::Index> binding;
    TextureKind kind = TextureKind::Texture2D;
    dxp::ComponentType element_type = dxp::ComponentType::F32;
    glz::generic meta;  ///< Null when absent, see CBufferFieldData.
  };
  struct CBuffer {
    std::string handle;
    AddResourceStep::Index set = 0U;
    std::optional<AddResourceStep::Index> binding;
    uint32_t size = 0;
    std::string type;
    std::vector<dxp::detail::CBufferFieldData> fields;
    glz::generic meta;
  };
  struct Sampler {
    std::string handle;
    AddResourceStep::Index set = 0U;
    std::optional<AddResourceStep::Index> binding;
    glz::generic meta;
  };

  std::string name;
  dxp::ConditionData condition;
  bool required = true;
  std::vector<Texture> textures;
  std::vector<CBuffer> cbuffers;
  std::vector<Sampler> samplers;
  std::vector<AddResourceStep::Input> inputs;

  [[nodiscard]] auto Compile() const -> std::expected<AddResourceStep, std::string>;
};

}  // namespace dxp::spirv::step

namespace glz {

template <>
struct meta<dxp::spirv::step::TextureKind> {
  using T = dxp::spirv::step::TextureKind;
  static constexpr auto value = enumerate("Texture2D", T::Texture2D, "Texture2DArray", T::Texture2DArray,
                                          "Texture3D", T::Texture3D, "TextureCube", T::TextureCube);
};

}  // namespace glz
