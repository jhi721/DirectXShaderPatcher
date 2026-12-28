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
#include "dxp/ExportTypes_impl.hpp"
#include "dxp/sm6/ResourceTypes_impl.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/StepResults.hpp"
#include "dxp/ValidationContext.hpp"

namespace dxp::spirv::step {

std::expected<dxp::AddResourceResults, std::string> Execute(const AddResourceStep& step, ExecutionContext& ctx);
std::expected<void, std::string> Validate(const AddResourceStep& step, ValidationContext& ctx);
std::string DescribeOutcome(const AddResourceStep& step, const dxp::AddResourceResults& results, const ExecutionContext& ctx);

/// @brief Shader-facing type of a declaration, as reported in bindings and declarations.
dxp::ResourceTypeInfo TypeInfoOf(const AddResourceStep::TextureDecl& texture);
dxp::ResourceTypeInfo TypeInfoOf(const AddResourceStep::UavDecl& uav);
dxp::ResourceTypeInfo TypeInfoOf(const AddResourceStep::CBufferDecl& cbuffer);
/// @brief The step's descriptors, without its inputs and outputs.
std::vector<dxp::ResourceDeclaration> Declarations(const AddResourceStep& step);
/// @brief Registers this step's cbuffer layouts for the fields that later steps read.
std::expected<void, std::string> ResolveCBufferReferences(const AddResourceStep& step, dxp::detail::CBufferLayouts& layouts);

/// @brief YAML deserialization struct for AddResourceStep.
struct AddResourceData {
  struct Texture {
    std::string handle;
    AddResourceStep::Index set = 0U;
    std::optional<AddResourceStep::Index> binding;
    bool reverse_bind = false;
    std::optional<AddResourceStep::Index> binding_limit;
    dxp::sm6::ResourceKind kind = dxp::sm6::ResourceKind::Texture2D;
    dxp::ComponentType element_type = dxp::ComponentType::F32;
    uint32_t stride = 0;
    glz::generic meta;  ///< Null when absent, see CBufferFieldData.
  };
  struct Uav {
    std::string handle;
    AddResourceStep::Index set = 0U;
    std::optional<AddResourceStep::Index> binding;
    bool reverse_bind = false;
    std::optional<AddResourceStep::Index> binding_limit;
    dxp::sm6::ResourceKind kind = dxp::sm6::ResourceKind::Texture2D;
    dxp::ComponentType element_type = dxp::ComponentType::F32;
    uint32_t stride = 0;
    std::string format;
    bool globally_coherent = false;
    glz::generic meta;
  };
  struct CBuffer {
    std::string handle;
    AddResourceStep::Index set = 0U;
    std::optional<AddResourceStep::Index> binding;
    bool reverse_bind = false;
    std::optional<AddResourceStep::Index> binding_limit;
    uint32_t size = 0;
    std::string type;
    std::vector<dxp::detail::CBufferFieldData> fields;
    glz::generic meta;
  };
  struct Sampler {
    std::string handle;
    AddResourceStep::Index set = 0U;
    std::optional<AddResourceStep::Index> binding;
    bool reverse_bind = false;
    std::optional<AddResourceStep::Index> binding_limit;
    glz::generic meta;
  };

  std::string name;
  dxp::ConditionData condition;
  bool required = true;
  std::vector<Texture> textures;
  std::vector<Uav> uavs;
  std::vector<CBuffer> cbuffers;
  std::vector<Sampler> samplers;
  std::vector<AddResourceStep::InputDecl> inputs;
  std::vector<AddResourceStep::OutputDecl> outputs;

  [[nodiscard]] auto Compile() const -> std::expected<AddResourceStep, std::string>;
};

}  // namespace dxp::spirv::step
