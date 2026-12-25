#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "dxp/Condition.hpp"
#include "dxp/ExportTypes.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::spirv::step {

/// @brief The textures a recipe can add: those that need no capability the module may not have.
enum class TextureKind : std::uint8_t {
  Texture2D,
  Texture2DArray,
  Texture3D,
  TextureCube,
};

/// @brief Step that declares descriptors and built-in inputs. Emits of later rules use them by their handle.
struct AddResourceStep {
  static constexpr std::string_view kind = "add_resource";
  using Results = dxp::AddResourceResults;

  /// @brief A set or a binding: a number, or the name of an env variable that has it.
  using Index = std::variant<std::string, uint32_t>;

  /// @brief Where a descriptor is. The handle is also its name in the module (OpName).
  struct Descriptor {
    std::string handle;
    Index set = 0U;
    std::optional<Index> binding;
    std::optional<MetaValue> meta;
  };

  /// @brief A sampled image without a sampler, like HLSL's.
  struct Texture : Descriptor {
    TextureKind kind = TextureKind::Texture2D;
    dxp::ComponentType element_type = dxp::ComponentType::F32;  ///< F32, U32 or I32.
  };

  /// @brief A uniform buffer.
  struct CBuffer : Descriptor {
    dxp::CBufferLayout layout;
  };

  struct Input {
    std::string handle;
    std::string built_in;  ///< The specification's name, like FragCoord.
  };

  std::string name;
  bool required = true;
  std::optional<ConditionNode> condition;

  std::vector<Texture> textures;
  std::vector<CBuffer> cbuffers;
  std::vector<Descriptor> samplers;
  std::vector<Input> inputs;
};

}  // namespace dxp::spirv::step
