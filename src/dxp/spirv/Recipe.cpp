#include <dxp/spirv/Recipe.hpp>

#define SPV_ENABLE_UTILITY_CODE  // SpvCapabilityToString
#include <spirv/unified1/spirv.h>

#include "dxp/RecipeEngine.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/spirv/Recipe_impl.hpp"
#include "dxp/spirv/ShaderProgram.hpp"

#include <expected>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace dxp::spirv {

std::expected<void, std::string> ValidateRecipe(const Recipe& recipe) {
  if (recipe.validated_.load(std::memory_order_acquire)) return {};
  if (auto result = dxp::detail::ValidateStepList(recipe.steps_); !result) return result;
  recipe.validated_.store(true, std::memory_order_release);
  return {};
}

uint32_t Recipe::GetVersion() const noexcept {
  return version_;
}

size_t Recipe::GetStepCount() const {
  return steps_.size();
}

std::vector<ResourceDeclaration> Recipe::GetDeclaredResources() const {
  std::vector<ResourceDeclaration> declarations;
  for (const auto& entry : steps_) {
    if (const auto* add = std::get_if<step::AddResourceStep>(&entry)) declarations.append_range(step::Declarations(*add));
  }
  return declarations;
}

std::expected<Recipe, std::string> Recipe::ParseFromFile(const std::string& path) {
  return dxp::detail::ParseRecipeFromFile<Recipe, RecipeData>(path);
}

std::expected<Recipe, std::string> Recipe::ParseFromText(const std::string& text, const std::string& source_name) {
  return dxp::detail::ParseRecipeFromText<Recipe, RecipeData>(text, source_name);
}

auto Recipe::Execute(std::span<const uint8_t> input,
                     const PatchOptions& options) const -> std::expected<RecipeReport, std::string> {
  if (auto valid = ValidateRecipe(*this); !valid) return std::unexpected(std::move(valid.error()));

  return dxp::detail::ExecuteSteps<ExecutionContext>(
      steps_, env_, input, options,
      [](std::span<const uint8_t> bytes, const PatchOptions&) -> std::expected<ExecutionContext, std::string> {
        auto program = ShaderProgram::FromBytes(bytes);
        if (!program) return std::unexpected(std::move(program.error()));
        ExecutionContext ctx;
        ctx.program = std::move(*program);
        ctx.major_version = ctx.program.MajorVersion();
        ctx.minor_version = ctx.program.MinorVersion();
        return ctx;
      },
      [](ExecutionContext& ctx, std::span<const uint8_t> input_bytes)
          -> std::expected<dxp::detail::ExecutionOutput, std::string> {
        dxp::detail::ExecutionOutput output;
        if (ctx.program_modified) {
          // Nothing keeps the captured values anymore.
          if (auto committed = ctx.program.Commit(); !committed) return std::unexpected(std::move(committed.error()));
          output.output_bytes = ctx.program.Serialize();
          for (const uint32_t capability : ctx.program.AddedCapabilities()) output.added_capabilities.emplace_back(SpvCapabilityToString(static_cast<SpvCapability>(capability)));
          output.added_extensions = ctx.program.AddedExtensions();
        } else {
          output.output_bytes.assign(input_bytes.begin(), input_bytes.end());
        }
        output.container_report.format = "SPIR-V";
        output.container_report.total_size_in_bytes = static_cast<uint32_t>(output.output_bytes.size());
        return output;
      });
}

}  // namespace dxp::spirv
