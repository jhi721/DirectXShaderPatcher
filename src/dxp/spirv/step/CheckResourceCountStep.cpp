#include <dxp/spirv/step/CheckResourceCountStep.hpp>

#include <expected>
#include <format>
#include <string>

#include <spirv/unified1/spirv.h>

#include "dxp/spirv/step/CheckResourceCountStep_impl.hpp"
#include "dxp/StepConcept.hpp"

namespace dxp::spirv::step {

std::expected<dxp::CheckResourceCountResults, std::string> Execute(const CheckResourceCountStep& step, ExecutionContext& ctx) {
  dxp::CheckResourceCountResults results;
  for (const Instruction& instruction : ctx.program.Instructions()) {
    if (instruction.opcode != SpvOpVariable) continue;
    const uint32_t storage = instruction.operands[0];
    if (storage != SpvStorageClassUniformConstant && storage != SpvStorageClassUniform && storage != SpvStorageClassStorageBuffer) continue;
    const Instruction* found = ctx.program.FindDescriptorType(instruction);
    if (found == nullptr) continue;
    const Instruction& type = *found;
    if (storage != SpvStorageClassUniformConstant) {
      // Before SPIR-V 1.3 storage buffers were uniforms with a decoration.
      ++(storage == SpvStorageClassStorageBuffer || ctx.program.FindDecoration(type.id, SpvDecorationBufferBlock) ? results.uavs : results.cbuffers);
    } else if (type.opcode == SpvOpTypeSampler) {
      ++results.samplers;
    } else if (type.opcode == SpvOpTypeSampledImage) {
      ++results.textures;
    } else if (type.opcode == SpvOpTypeImage) {
      ++(type.operands[5] == 2 ? results.uavs : results.textures);
    }
  }
  results.total = results.textures + results.samplers + results.cbuffers + results.uavs;
  ctx.state[step.name] = true;
  return results;
}

std::expected<void, std::string> Validate(const CheckResourceCountStep& step, ValidationContext& ctx) {
  if (!ctx.names.insert(step.name).second) return std::unexpected("the name '" + step.name + "' is taken by another step");
  return ValidateCondition<CheckResourceCountStep::Results>(step.condition, ctx);
}

std::string DescribeOutcome(const CheckResourceCountStep& /*step*/, const dxp::CheckResourceCountResults& results, const ExecutionContext& /*ctx*/) {
  return std::format("counted {} textures, {} samplers, {} cbuffers and {} uavs", results.textures, results.samplers, results.cbuffers, results.uavs);
}

static_assert(RecipeStep<CheckResourceCountStep>);
static_assert(ExecutableStep<CheckResourceCountStep, ExecutionContext>);

}  // namespace dxp::spirv::step
