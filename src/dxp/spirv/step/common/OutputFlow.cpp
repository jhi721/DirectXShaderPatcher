#include "dxp/spirv/step/common/OutputFlow.hpp"

#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <format>
#include <set>
#include <utility>

namespace dxp::spirv::step::common {
namespace {

constexpr size_t kMaxValues = 100'000;
constexpr uint32_t kMaxOutputs = 64;  // Elements of an array of outputs, far more than there are.

struct Leaf {
  std::vector<uint32_t> path;  ///< In the variable.
  uint32_t location = 0;
  uint32_t component = 0;
};

std::vector<Leaf> FindLeaves(const ShaderProgram& program, uint32_t type, uint32_t location, uint32_t component) {
  std::vector<Leaf> leaves;
  const auto add_vector = [&](uint32_t vector, const std::vector<uint32_t>& path, uint32_t at) {
    const auto shape = program.ShapeOf(vector);
    if (!shape) return;
    for (uint32_t i = 0; i < shape->count; ++i) {
      std::vector<uint32_t> component_path = path;
      if (shape->count > 1) component_path.push_back(i);
      leaves.push_back({std::move(component_path), at, component + i});
    }
  };
  const uint32_t definition = program.FindDefinition(type);
  if (definition != kNone && program.Instructions()[definition].opcode == SpvOpTypeArray) {
    const auto operands = program.Instructions()[definition].operands;
    const auto length = program.ConstantValue({operands[1]});
    for (uint32_t i = 0; length && i < kMaxOutputs && i < *length; ++i) add_vector(operands[0], {i}, location + i);
  } else {
    add_vector(type, {}, location);
  }
  return leaves;
}

/// @brief Makes the new values on the way to the output, each once. A loop's values depend on each other, so a new one
/// has its id before what it is made of.
class Redirection {
 public:
  Redirection(ShaderProgram& program, const OutputFlow& flow, const std::map<Component, Component>& replaced)
      : program_(program), flow_(flow), made_(replaced) {
    std::map<Component, std::vector<Component>> users;
    for (const auto& [value, merge] : flow.values) {
      if (!merge) continue;
      for (const Component& source : merge->sources) users[program.Trace(source)].push_back(value);
    }
    std::vector<Component> waiting;
    for (const auto& [value, with] : replaced) waiting.push_back(value);
    while (!waiting.empty()) {
      const Component value = std::move(waiting.back());
      waiting.pop_back();
      for (const Component& user : users[value]) {
        if (!replaced.contains(user) && affected_.insert(user).second) waiting.push_back(user);
      }
    }
  }

  /// @brief The new value, nullopt when it is still the old one.
  std::optional<Component> Find(const Component& source) {
    const Component value = program_.Trace(source);
    if (const auto it = made_.find(value); it != made_.end()) return it->second;
    if (!affected_.contains(value)) return std::nullopt;
    const Merge& merge = *flow_.values.at(value);
    const uint32_t definition = program_.FindDefinition(value.id);
    const uint32_t scalar = ScalarOf(value);
    const Component made{program_.NewId()};
    uint32_t variable = 0;
    if (merge.from_variable) {
      // A variable of its own, written wherever the old one is.
      const uint32_t pointer = program_.AddType(SpvOpTypePointer, {SpvStorageClassFunction, scalar});
      variable = program_.Insert(program_.VariablesBegin(definition), SpvOpVariable, pointer, {SpvStorageClassFunction});
      program_.InsertAs(made.id, definition + 1, SpvOpLoad, scalar, {variable});
    }
    made_.emplace(value, made);
    waiting_.push_back({value, made.id, variable, scalar});
    return made;
  }

  void Finish() {
    while (!waiting_.empty()) {
      const Waiting next = std::move(waiting_.back());
      waiting_.pop_back();
      const Merge& merge = *flow_.values.at(next.value);
      std::vector<uint32_t> phi;
      for (size_t i = 0; i < merge.sources.size(); ++i) {
        const uint32_t from = merge.instructions[i];
        const bool reachable = program_.IsReachable(from);
        const Component source = reachable ? Find(merge.sources[i]).value_or(merge.sources[i]) : merge.sources[i];
        const uint32_t at = merge.from_variable ? from + 1 : program_.BlockEnd(from);
        const uint32_t id = program_.Compose(at, {&source, 1}, next.scalar);
        if (merge.from_variable) {
          program_.Insert(at, SpvOpStore, 0, {next.variable, id});
        } else {
          phi.insert(phi.end(), {id, program_.Instructions()[from].id});
        }
      }
      if (!merge.from_variable) {
        program_.InsertAs(next.id, program_.FindDefinition(next.value.id), SpvOpPhi, next.scalar, std::move(phi));
      }
    }
  }

 private:
  struct Waiting {
    Component value;
    uint32_t id = 0;
    uint32_t variable = 0;
    uint32_t scalar = 0;
  };

  /// @brief The type of a number in a value of any type.
  [[nodiscard]] uint32_t ScalarOf(const Component& component) const { return program_.TypeAt(program_.TypeOf(component.id), component.path); }

  ShaderProgram& program_;
  const OutputFlow& flow_;
  std::map<Component, Component> made_;
  std::set<Component> affected_;
  std::vector<Waiting> waiting_;
};

}  // namespace

std::expected<OutputFlow, std::string> FindOutputFlow(const ShaderProgram& program, const FeedsPattern& pattern) {
  OutputFlow flow;
  bool pixel_shader = false;
  std::map<uint32_t, uint32_t> locations;
  std::map<uint32_t, uint32_t> components;
  std::set<uint32_t> second_sources;
  for (const Instruction& instruction : program.Instructions()) {
    if (instruction.opcode == SpvOpEntryPoint) pixel_shader |= instruction.operands[0] == SpvExecutionModelFragment;
    if (instruction.opcode == SpvOpFunction) break;
    if (instruction.opcode != SpvOpDecorate || instruction.operands.size() < 3) continue;
    const uint32_t target = instruction.operands[0];
    if (instruction.operands[1] == SpvDecorationLocation) locations[target] = instruction.operands[2];
    if (instruction.operands[1] == SpvDecorationComponent) components[target] = instruction.operands[2];
    if (instruction.operands[1] == SpvDecorationIndex && instruction.operands[2] != 0) second_sources.insert(target);
  }
  if (!pixel_shader) return flow;

  std::vector<Component> waiting;
  for (const Instruction& instruction : program.Instructions()) {
    if (instruction.opcode != SpvOpVariable || instruction.operands[0] != SpvStorageClassOutput) continue;
    const auto location = locations.find(instruction.id);
    if (location == locations.end() || second_sources.contains(instruction.id)) continue;
    const uint32_t pointer = program.FindDefinition(instruction.type);
    if (pointer == kNone || program.Instructions()[pointer].opcode != SpvOpTypePointer) continue;
    const auto component = components.find(instruction.id);
    const std::vector<Leaf> leaves = FindLeaves(program, program.Instructions()[pointer].operands[1], location->second,
                                                component != components.end() ? component->second : 0);
    for (const VariableStoreInfo& store : program.StoresTo(instruction.id)) {
      const uint32_t value = program.Instructions()[store.instruction].operands[1];
      for (const Leaf& leaf : leaves) {
        if (leaf.location != pattern.output || leaf.component > 3 || !pattern.components.contains("xyzw"[leaf.component])) continue;
        if (leaf.path.size() < store.path.size() || !std::ranges::equal(std::span(leaf.path).first(store.path.size()), store.path)) continue;
        Component source{value, {leaf.path.begin() + static_cast<std::ptrdiff_t>(store.path.size()), leaf.path.end()}};
        waiting.push_back(source);
        flow.sinks.push_back({store.instruction, std::move(source)});
      }
    }
  }
  while (!waiting.empty()) {
    const Component value = program.Trace(waiting.back());
    waiting.pop_back();
    const auto [it, added] = flow.values.try_emplace(value);
    if (!added) continue;
    if (flow.values.size() > kMaxValues) return std::unexpected(std::format("too many values get into output {}", pattern.output));
    it->second = program.FindMerge(value);
    if (it->second) waiting.insert(waiting.end(), it->second->sources.begin(), it->second->sources.end());
  }
  return flow;
}

void RedirectOutput(ShaderProgram& program, const OutputFlow& flow, const std::map<Component, Component>& replaced) {
  Redirection redirection(program, flow, replaced);
  std::map<uint32_t, std::vector<std::pair<Component, Component>>> changes;  // By store, the old and the new source.
  for (const OutputFlow::Sink& sink : flow.sinks) {
    if (auto with = redirection.Find(sink.source)) changes[sink.store].emplace_back(sink.source, std::move(*with));
  }
  redirection.Finish();
  for (const auto& [store, sources] : changes) {
    uint32_t value = program.Instructions()[store].operands[1];
    const uint32_t type = program.TypeOf(value);
    if (const auto shape = program.ShapeOf(type)) {
      std::vector<Component> components = program.ComponentsOf(value);
      for (const auto& [source, with] : sources) components[source.path.empty() ? 0 : source.path[0]] = with;
      value = program.Compose(store, components, shape->scalar);
    } else {
      for (const auto& [source, with] : sources) {
        const uint32_t scalar = program.TypeAt(type, source.path);
        std::vector<uint32_t> operands = {program.Compose(store, {&with, 1}, scalar), value};
        operands.insert(operands.end(), source.path.begin(), source.path.end());
        value = program.Insert(store, SpvOpCompositeInsert, type, std::move(operands));
      }
    }
    program.SetOperand(store, 1, value);
  }
}

}  // namespace dxp::spirv::step::common
