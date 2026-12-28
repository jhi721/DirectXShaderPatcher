#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "dxp/Condition.hpp"
#include "dxp/ExportTypes.hpp"
#include "dxp/sm6/ResourceTypes.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::spirv::step {

/// @brief Step that declares descriptors, inputs and outputs. Emits of later rules use them by their handle.
struct AddResourceStep {
  static constexpr std::string_view kind = "add_resource";
  using Results = dxp::AddResourceResults;

  /// @brief A set or a binding: a number, or the name of an env variable that has it.
  using Index = std::variant<std::string, uint32_t>;

  /// @brief Where a descriptor is. The handle is also its name in the module (OpName).
  struct Descriptor {
    std::string handle;
    Index set = 0U;
    std::optional<Index> binding;        ///< Unset: the lowest free one of the set.
    bool reverse_bind = false;           ///< Without a binding: the highest free one below `binding_limit`.
    std::optional<Index> binding_limit;  ///< Default 128, as in SM5, where t127 is the last texture.
    std::optional<MetaValue> meta;
  };

  /// @brief A sampled image without a sampler, like HLSL's, or a buffer that is only read.
  struct TextureDecl : Descriptor {
    dxp::sm6::ResourceKind kind = dxp::sm6::ResourceKind::Texture2D;  ///< A texture or a buffer. A UAV can't be a cube.
    dxp::ComponentType element_type = dxp::ComponentType::F32;        ///< F32, U32 or I32.
    uint32_t stride = 0;                                              ///< Of a StructuredBuffer's elements, in bytes.
  };

  /// @brief A storage image or a storage buffer.
  struct UavDecl : TextureDecl {
    std::string format;  ///< Of a storage image: the specification's name, like Rgba16f, or Unknown.
    bool globally_coherent = false;
  };

  using SamplerDecl = Descriptor;

  /// @brief A uniform buffer.
  struct CBufferDecl : Descriptor {
    dxp::CBufferLayout layout;
  };

  /// @brief A built-in or a location. The shader's own one is used when it has it.
  struct InputDecl {
    std::string handle;
    std::string built_in;  ///< The specification's name, like FragCoord.
    std::optional<uint32_t> location;
    std::optional<uint32_t> component;             ///< The first one of the location, default 0.
    std::optional<dxp::ComponentType> comp_type;   ///< F32, U32 or I32. Default: the shader's own, else F32.
    std::optional<uint32_t> vector_size;           ///< 1..4 components. Default: the shader's own, else 4.
    std::optional<InterpolationMode> interp_mode;  ///< Pixel shaders. Default: the shader's own, else linear, constant for integers.
  };

  /// @brief The same for an output.
  struct OutputDecl {
    std::string handle;
    std::string built_in;
    std::optional<uint32_t> location;
    std::optional<uint32_t> component;
    std::optional<dxp::ComponentType> comp_type;
    std::optional<uint32_t> vector_size;
  };

  std::string name;
  bool required = true;
  std::optional<ConditionNode> condition;

  std::vector<TextureDecl> textures;
  std::vector<UavDecl> uavs;
  std::vector<CBufferDecl> cbuffers;
  std::vector<SamplerDecl> samplers;
  std::vector<InputDecl> inputs;
  std::vector<OutputDecl> outputs;
};

}  // namespace dxp::spirv::step
