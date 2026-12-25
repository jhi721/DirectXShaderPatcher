#include <dxp/spirv/step/ApplyRuleStep.hpp>

#include <DirectXPackedVector.h>
#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <bit>
#include <expected>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "dxp/spirv/step/ApplyRuleStep_impl.hpp"
#include "dxp/spirv/step/common/Emit.hpp"
#include "dxp/spirv/step/common/Match.hpp"
#include "dxp/spirv/step/common/OutputFlow.hpp"
#include "dxp/StepConcept.hpp"

namespace dxp::spirv::step {
using common::ComposeValue;
using common::Emit;
using common::EmitContext;
using common::EmittedValue;
using common::FindMatches;
using common::FindOutputFlow;
using common::MatchResult;
using common::OutputFlow;
using common::RedirectOutput;

namespace {

void CollectCaptures(const EmitValue& value, std::vector<std::string>& names) {
  if (!value.capture.empty()) names.push_back(value.capture);
  for (const EmitValue& operand : value.operands) CollectCaptures(operand, names);
}

uint64_t BitsOf(dxp::ComponentType type, double value) {
  switch (type) {
    case dxp::ComponentType::F16:
      return DirectX::PackedVector::XMConvertFloatToHalf(static_cast<float>(value));
    case dxp::ComponentType::F32:
      return std::bit_cast<uint32_t>(static_cast<float>(value));
    case dxp::ComponentType::F64:
      return std::bit_cast<uint64_t>(value);
    case dxp::ComponentType::I8:
      return static_cast<uint8_t>(static_cast<int64_t>(value));
    case dxp::ComponentType::I16:
      return static_cast<uint16_t>(static_cast<int64_t>(value));
    case dxp::ComponentType::I32:
      return static_cast<uint32_t>(static_cast<int64_t>(value));
    case dxp::ComponentType::I64:
      return static_cast<uint64_t>(static_cast<int64_t>(value));
    default:
      return static_cast<uint64_t>(value);
  }
}

/// @brief The first place where the result of an instruction can be used.
uint32_t PlaceAfter(const ShaderProgram& program, uint32_t instruction) {
  const auto instructions = program.Instructions();
  const bool phi = instructions[instruction].opcode == SpvOpPhi;
  const auto is_top = [](uint32_t opcode) { return opcode == SpvOpPhi || opcode == SpvOpLine || opcode == SpvOpNoLine; };
  do {
    ++instruction;
  } while (phi && is_top(instructions[instruction].opcode));
  return instruction;
}

/// @brief One match's part of a rewrite.
class Rewrite {
 public:
  Rewrite(ExecutionContext& ctx, const Rule& rule, const MatchResult& match, uint32_t owner)
      : ctx_(ctx), program_(ctx.program), rule_(rule), match_(match), owner_(owner) {}

  /// @brief `redirected` gets what an output has to get instead, for a rule with `feeds`.
  std::expected<void, std::string> Apply(std::map<Component, Component>& redirected) {
    const auto place = FindPlace();
    if (!place) return std::unexpected(place.error());
    const EmitContext emit{.execution = ctx_, .program = program_, .before = *place, .owner = owner_, .resolve = [this](const std::string& name) { return FindValue(name); }};
    for (const EmitPattern& pattern : rule_.emit) {
      auto value = Emit(pattern, emit);
      if (!value) return std::unexpected(std::move(value.error()));
      if (!pattern.replace_captured.empty()) {
        if (auto replaced = Replace(pattern.replace_captured, *value, emit, redirected); !replaced) return replaced;
      }
      if (!pattern.name.empty()) emitted_.emplace(pattern.name, std::move(*value));
    }
    return {};
  }

 private:
  [[nodiscard]] const std::vector<Component>& Captured(const std::string& name) const {
    const auto local = match_.captures.find(name);
    return local != match_.captures.end() ? local->second : ctx_.captures.at(name).components;
  }

  [[nodiscard]] std::expected<EmittedValue, std::string> FindValue(const std::string& name) const {
    if (const auto emitted = emitted_.find(name); emitted != emitted_.end()) return emitted->second;
    if (!match_.captures.contains(name)) {
      const auto captured = ctx_.captures.find(name);
      if (captured == ctx_.captures.end()) return std::unexpected(std::format("'{}' wasn't captured, its rule didn't match", name));
      if (captured->second.ambiguous) return std::unexpected(std::format("'{}' was captured several times, by a rule that matched them all", name));
    }
    EmittedValue value{.components = Captured(name)};
    value.scalar = ScalarOf(value.components[0]);
    if (program_.ScalarType(value.scalar) == ComponentType::Invalid) return std::unexpected(std::format("'{}' isn't a number", name));
    if (std::ranges::any_of(value.components, [&](const Component& component) { return ScalarOf(component) != value.scalar; })) {
      return std::unexpected(std::format("the components of '{}' have different types", name));
    }
    return value;
  }

  [[nodiscard]] uint32_t ScalarOf(const Component& component) const { return program_.TypeAt(program_.TypeOf(component.id), component.path); }

  /// @brief The id a capture is all of.
  [[nodiscard]] std::expected<uint32_t, std::string> FindReplaced(const std::string& name) const {
    const std::vector<Component>& components = Captured(name);
    const uint32_t id = components[0].id;
    if (components != program_.ComponentsOf(id)) return std::unexpected(std::format("can't replace '{}': it is made of parts of other values", name));
    const uint32_t definition = program_.FindDefinition(id);
    if (definition == kNone || !program_.IsReachable(definition)) return std::unexpected(std::format("can't replace '{}': it isn't calculated in the shader", name));
    return id;
  }

  /// @brief After the first replaced value where all captures are known, else after the matched instruction.
  std::expected<uint32_t, std::string> FindPlace() const {
    std::vector<uint32_t> places;
    std::vector<std::string> names;
    for (const EmitPattern& pattern : rule_.emit) {
      CollectCaptures(pattern, names);
      if (pattern.replace_captured.empty() || rule_.match.feeds) continue;
      const auto id = FindReplaced(pattern.replace_captured);
      if (!id) return std::unexpected(id.error());
      places.push_back(PlaceAfter(program_, program_.FindDefinition(*id)));
    }
    std::ranges::sort(places);
    places.push_back(PlaceAfter(program_, match_.root));
    std::string missing;
    for (const uint32_t place : places) {
      missing.clear();
      for (const std::string& name : names) {
        if (!match_.captures.contains(name) && !ctx_.captures.contains(name)) continue;  // Emitted, or an error of FindValue.
        if (std::ranges::all_of(Captured(name), [&](const Component& component) { return program_.IsAvailable(component.id, place); })) continue;
        missing = name;
        break;
      }
      if (missing.empty()) return place;
    }
    return std::unexpected(std::format("'{}' isn't calculated on every way to the matched instruction", missing));
  }

  std::expected<void, std::string> Replace(const std::string& name, const EmittedValue& value, const EmitContext& emit,
                                           std::map<Component, Component>& redirected) {
    const std::vector<Component>& old = Captured(name);
    if (value.components.size() != 1 && value.components.size() != old.size()) {
      return std::unexpected(std::format("can't replace '{}': it has {} components, the new value {}", name, old.size(), value.components.size()));
    }
    if (ScalarOf(old[0]) != value.scalar) return std::unexpected(std::format("can't replace '{}': the new value has another type", name));
    if (rule_.match.feeds) {
      for (size_t i = 0; i < old.size(); ++i) redirected.emplace(old[i], value.components[value.components.size() == 1 ? 0 : i]);
      return {};
    }
    const uint32_t with = ComposeValue(value, static_cast<uint32_t>(old.size()), emit);
    if (auto replaced = program_.Replace(old[0].id, with, emit.before, owner_); !replaced) {
      return std::unexpected(std::format("can't replace '{}': {}", name, replaced.error()));
    }
    return {};
  }

  ExecutionContext& ctx_;
  ShaderProgram& program_;
  const Rule& rule_;
  const MatchResult& match_;
  uint32_t owner_;
  std::map<std::string, EmittedValue> emitted_;
};

/// @brief Tells the host about captured constants and descriptors.
void Export(const std::string& name, const std::vector<Component>& components, ExecutionContext& ctx) {
  const ShaderProgram& program = ctx.program;
  dxp::ImmediateValue immediate{.name = name, .type = program.ScalarType(program.TypeAt(program.TypeOf(components[0].id), components[0].path))};
  for (const Component& component : components) {
    if (const auto number = program.ConstantValue(component)) immediate.raw_values.push_back(BitsOf(immediate.type, *number));
  }
  if (immediate.raw_values.size() == components.size()) {
    ctx.immediate_exports[name] = std::move(immediate);
    return;
  }
  const auto resource = program.FindResource(program.Trace(components[0]));
  if (!resource) return;
  const Instruction& variable = program.Instructions()[program.FindDefinition(resource->variable)];
  const Instruction* type = program.FindDescriptorType(variable);
  dxp::ResourceUsage usage{.handle = name, .register_index = resource->binding, .space = resource->set};
  if (variable.operands[0] == SpvStorageClassStorageBuffer || (type != nullptr && type->opcode == SpvOpTypeImage && type->operands[5] == 2)) {
    usage.binding_class = BindingClass::Uav;
  } else if (variable.operands[0] == SpvStorageClassUniform) {
    usage.binding_class = type != nullptr && program.FindDecoration(type->id, SpvDecorationBufferBlock) ? BindingClass::Uav : BindingClass::CBuffer;
  } else {
    usage.binding_class = type != nullptr && type->opcode == SpvOpTypeSampler ? BindingClass::Sampler : BindingClass::Texture;
  }
  ctx.resource_exports[name] = std::move(usage);
}

void PublishCaptures(const std::vector<MatchResult>& matches, ExecutionContext& ctx) {
  for (const MatchResult& match : matches) {
    for (const auto& [name, components] : match.captures) {
      Export(name, components, ctx);
      const auto [it, added] = ctx.captures.try_emplace(name, CapturedValue{.components = components});
      if (!added && it->second.components != components) it->second.ambiguous = true;
    }
  }
}

}  // namespace

std::expected<dxp::ApplyRuleResults, std::string> Execute(const ApplyRuleStep& step, ExecutionContext& ctx) {
  const auto fail = [&](std::string_view reason) { return std::unexpected(std::format("apply_rule '{}': {}", step.name, reason)); };
  OutputFlow flow;
  if (step.rule.match.feeds) {
    auto found = FindOutputFlow(ctx.program, *step.rule.match.feeds);
    if (!found) return fail(found.error());
    flow = std::move(*found);
  }
  auto matches = FindMatches(step.rule.match, {.program = ctx.program, .variables = ctx.variables, .captures = ctx.captures, .output = step.rule.match.feeds ? &flow : nullptr});
  if (!matches) return fail(matches.error());
  if (!matches->empty() && step.match_mode == MatchKind::First) matches->resize(1);
  if (!matches->empty() && step.match_mode == MatchKind::Last) matches->erase(matches->begin(), matches->end() - 1);

  dxp::ApplyRuleResults results{.match_count = static_cast<uint32_t>(matches->size())};
  ctx.state[step.name] = !matches->empty();
  PublishCaptures(*matches, ctx);
  if (matches->empty() || step.rule.emit.empty()) return results;

  std::map<Component, Component> redirected;
  for (uint32_t i = 0; i < matches->size(); ++i) {
    if (auto applied = Rewrite(ctx, step.rule, (*matches)[i], i + 1).Apply(redirected); !applied) return fail(applied.error());
  }
  if (step.rule.match.feeds) RedirectOutput(ctx.program, flow, redirected);

  std::unordered_set<uint32_t> captured;
  for (const auto& [name, value] : ctx.captures) {
    for (const Component& component : value.components) captured.insert(component.id);
  }
  if (auto committed = ctx.program.Commit(captured); !committed) return fail(committed.error());
  ctx.program_modified = true;
  results.applied_count = results.match_count;
  return results;
}

std::expected<void, std::string> Validate(const ApplyRuleStep& step, ValidationContext& ctx) {
  if (!ctx.names.insert(step.name).second) return std::unexpected("the name '" + step.name + "' is taken by another step");
  if (auto valid = ValidateCondition<ApplyRuleStep::Results>(step.condition, ctx); !valid) return valid;
  return ValidateRule(step.rule, ctx);
}

std::expected<void, std::string> ResolveCBufferReferences(const ApplyRuleStep& step, const dxp::detail::CBufferLayouts& layouts) {
  for (const EmitPattern& emit : step.rule.emit) {
    if (auto valid = ValidateFields(emit, layouts); !valid) return valid;
  }
  return {};
}

std::string DescribeOutcome(const ApplyRuleStep& step, const dxp::ApplyRuleResults& results, const ExecutionContext& /*ctx*/) {
  if (results.match_count == 0) return "no match";
  return std::format("matched {} time{}, {}", results.match_count, results.match_count == 1 ? "" : "s", step.rule.emit.empty() ? "nothing to emit" : "applied");
}

static_assert(RecipeStep<ApplyRuleStep>);
static_assert(ExecutableStep<ApplyRuleStep, ExecutionContext>);

}  // namespace dxp::spirv::step
