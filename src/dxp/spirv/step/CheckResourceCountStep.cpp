#include <dxp/spirv/step/CheckResourceCountStep.hpp>

#include <expected>
#include <format>
#include <string>
#include <unordered_set>

#include <spirv/unified1/spirv.h>

#include "dxp/spirv/step/CheckResourceCountStep_impl.hpp"
#include "dxp/StepConcept.hpp"

namespace dxp::spirv::step {

namespace {

/// @brief The type a descriptor's variable has behind its pointer and arrays, kNone when it isn't known.
uint32_t FindDescriptorType(const ShaderProgram& program, uint32_t pointer) {
  uint32_t type = program.FindDefinition(pointer);
  if (type == kNone || program.Instructions()[type].opcode != SpvOpTypePointer) return kNone;
  type = program.FindDefinition(program.Instructions()[type].operands[1]);
  const auto is_array = [&] { return program.Instructions()[type].opcode == SpvOpTypeArray || program.Instructions()[type].opcode == SpvOpTypeRuntimeArray; };
  for (int depth = 0; type != kNone && is_array() && depth < 16; ++depth) type = program.FindDefinition(program.Instructions()[type].operands[0]);
  return type;
}

}  // namespace

std::expected<dxp::CheckResourceCountResults, std::string> Execute(const CheckResourceCountStep& step, ExecutionContext& ctx) {
  dxp::CheckResourceCountResults results;
  std::unordered_set<uint32_t> old_storage_buffers;  // Before SPIR-V 1.3 they were uniforms with a decoration.
  for (const Instruction& instruction : ctx.program.Instructions()) {
    if (instruction.opcode == SpvOpDecorate && instruction.operands[1] == SpvDecorationBufferBlock) old_storage_buffers.insert(instruction.operands[0]);
    if (instruction.opcode != SpvOpVariable) continue;
    const uint32_t storage = instruction.operands[0];
    if (storage != SpvStorageClassUniformConstant && storage != SpvStorageClassUniform && storage != SpvStorageClassStorageBuffer) continue;
    const uint32_t definition = FindDescriptorType(ctx.program, instruction.type);
    if (definition == kNone) continue;
    const Instruction& type = ctx.program.Instructions()[definition];
    if (storage != SpvStorageClassUniformConstant) {
      ++(storage == SpvStorageClassStorageBuffer || old_storage_buffers.contains(type.id) ? results.uavs : results.cbuffers);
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
