#include "dxp/spirv/step/common/Match.hpp"

#include <DirectXPackedVector.h>
#include <spirv/unified1/GLSL.std.450.h>
#include <spirv/unified1/spirv.h>

#include <algorithm>
#include <format>
#include <optional>
#include <utility>

#include "dxp/spirv/InstructionInfo.hpp"
#include "dxp/spirv/step/common/Rule_impl.hpp"

namespace dxp::spirv::step::common {
namespace {

constexpr uint32_t kMaxGoals = 1'000'000;  // For one instruction. Real patterns take a few hundred.

/// @brief A pattern with its names looked up.
struct Node {
  std::vector<uint32_t> opcodes;  ///< One of them, empty for any value.
  std::optional<GroupOperation> group_operation;
  bool any_constant = false;
  std::string capture;
  std::string match_capture;
  std::optional<std::vector<double>> constant;
  std::optional<ResourcePattern> resource;
  std::vector<double> offsets;  ///< Of the resource.
  std::vector<Node> operands;
  std::vector<Node> alternatives;  ///< For a group: any of them.
};

Node MakeNode(std::vector<uint32_t> opcodes, std::vector<Node> operands) {
  Node node;
  node.opcodes = std::move(opcodes);
  node.operands = std::move(operands);
  return node;
}

Node MakeConstant(double value) {
  Node node;
  node.constant = {value};
  return node;
}

Node OperandOr(const std::vector<Node>& operands, size_t index) {
  return index < operands.size() ? operands[index] : Node{};
}

constexpr uint32_t kFMin = kGlsl | GLSLstd450FMin;
constexpr uint32_t kFMax = kGlsl | GLSLstd450FMax;
constexpr uint32_t kNMin = kGlsl | GLSLstd450NMin;
constexpr uint32_t kNMax = kGlsl | GLSLstd450NMax;

struct Group {
  std::string_view name;
  size_t operands = 0;
  std::vector<Node> (*make)(const std::vector<Node>& operands) = nullptr;
};

constexpr Group kGroups[] = {
    {"saturate", 1, [](const std::vector<Node>& operands) -> std::vector<Node> {
       const Node value = OperandOr(operands, 0);
       const Node zero = MakeConstant(0.0);
       const Node one = MakeConstant(1.0);
       return {MakeNode({kGlsl | GLSLstd450FClamp, kGlsl | GLSLstd450NClamp}, {value, zero, one}),
               MakeNode({kFMin, kNMin}, {MakeNode({kFMax, kNMax}, {value, zero}), one}),
               MakeNode({kFMax, kNMax}, {MakeNode({kFMin, kNMin}, {value, one}), zero})};
     }},
    // Of D3D's meaning only the instruction: compilers guard it in many ways, or don't.
    {"ftoi", 1, [](const std::vector<Node>& operands) -> std::vector<Node> { return {MakeNode({SpvOpConvertFToS}, operands)}; }},
    {"ftou", 1, [](const std::vector<Node>& operands) -> std::vector<Node> { return {MakeNode({SpvOpConvertFToU}, operands)}; }},
    {"udiv", 2, [](const std::vector<Node>& operands) -> std::vector<Node> { return {MakeNode({SpvOpUDiv}, operands)}; }},
    {"umod", 2, [](const std::vector<Node>& operands) -> std::vector<Node> { return {MakeNode({SpvOpUMod}, operands)}; }},
    {"mad", 3, [](const std::vector<Node>& operands) -> std::vector<Node> {
       const Node a = OperandOr(operands, 0);
       const Node b = OperandOr(operands, 1);
       const Node c = OperandOr(operands, 2);
       return {MakeNode({kGlsl | GLSLstd450Fma}, {a, b, c}), MakeNode({SpvOpFAdd}, {MakeNode({SpvOpFMul, SpvOpVectorTimesScalar}, {a, b}), c})};
     }},
};

const Group* FindGroup(std::string_view name) {
  const auto* found = std::ranges::find(kGroups, name, &Group::name);
  return found != std::end(kGroups) ? found : nullptr;
}

/// @brief Values are followed through these, so no value is ever calculated by one.
bool IsFollowed(uint32_t opcode) {
  switch (opcode) {
    case SpvOpCopyObject:
    case SpvOpCompositeConstruct:
    case SpvOpCompositeExtract:
    case SpvOpCompositeInsert:
    case SpvOpVectorShuffle:
      return true;
    default:
      return false;
  }
}

/// @brief How many of the operands from the first one on are ids. The rest can't be matched.
size_t CountOperands(const InstructionInfo& info) {
  std::string_view kinds = info.operands;
  while (kinds.starts_with('t') || kinds.starts_with('r')) kinds.remove_prefix(1);
  kinds.remove_prefix(info.FirstOperand());
  return std::min(kinds.find_first_not_of('i'), kinds.size());
}

using Variables = std::unordered_map<std::string, PrimitiveValue>;

template <typename Pattern>
std::expected<Node, std::string> Resolve(const Pattern& pattern, const Variables& variables) {
  Node node;
  node.capture = pattern.capture;
  if constexpr (requires { pattern.match_capture; }) {
    node.match_capture = pattern.match_capture;
    if (pattern.constant) {
      auto constant = ResolveConstant(*pattern.constant, variables);
      if (!constant) return std::unexpected(std::move(constant.error()));
      node.constant = std::move(*constant);
    }
    node.resource = pattern.resource;
    if (pattern.resource && pattern.resource->offset) {
      auto offsets = ResolveConstant(*pattern.resource->offset, variables);
      if (!offsets) return std::unexpected(std::move(offsets.error()));
      node.offsets = std::move(*offsets);
    }
  }
  std::vector<Node> operands;
  for (const ValuePattern& operand : pattern.operands) {
    auto resolved = Resolve(operand, variables);
    if (!resolved) return resolved;
    operands.push_back(std::move(*resolved));
  }
  if (pattern.op.empty()) return node;
  if (pattern.op == "constant") {
    node.any_constant = true;
  } else if (const Group* group = FindGroup(pattern.op)) {
    node.alternatives = group->make(operands);
  } else {
    node.opcodes = {FindInstructionInfo(pattern.op)->opcode};
    if (node.opcodes[0] == SpvOpFMul) node.opcodes.push_back(SpvOpVectorTimesScalar);
    node.group_operation = pattern.group_operation;
    node.operands = std::move(operands);
  }
  return node;
}

/// @brief Compares at the precision the module has the constant in.
bool SameConstant(ComponentType type, double value, double wanted) {
  if (type == ComponentType::F32) return static_cast<float>(value) == static_cast<float>(wanted);
  if (type == ComponentType::F16) {
    return DirectX::PackedVector::XMConvertFloatToHalf(static_cast<float>(value)) == DirectX::PackedVector::XMConvertFloatToHalf(static_cast<float>(wanted));
  }
  return value == wanted;
}

class Matcher {
 public:
  explicit Matcher(const MatchContext& ctx) : ctx_(ctx) {}

  /// @brief Matches an instruction. Every component of its result has to match, on its own way through the module.
  bool MatchRoot(const Node& root, uint32_t instruction, const std::vector<uint32_t>& calls, MatchResult& result) {
    const uint32_t id = ctx_.program.Instructions()[instruction].id;
    std::vector<Component> value = id != 0 ? ComponentsOf(id, calls) : std::vector<Component>{{.calls = calls}};
    result.root = instruction;
    result.calls = calls;
    result.captures.clear();
    result.lanes.clear();
    for (uint32_t i = 0; i < value.size(); ++i) {
      if (ctx_.output == nullptr || ctx_.output->values.contains(value[i])) result.lanes.push_back(i);
    }
    std::vector<Captures> lanes;
    for (uint32_t i = 0; i < result.lanes.size(); ++i) {
      Captures captures;
      const Goal goal{.node = &root, .value = {value[result.lanes[i]]}, .lane = i, .width = static_cast<uint32_t>(result.lanes.size()), .instruction = instruction};
      if (!Solve({goal}, captures)) return false;
      lanes.push_back(std::move(captures));
    }
    return !lanes.empty() && Combine(lanes, result.captures);
  }

  void StartBudget() { goals_ = 0; }
  [[nodiscard]] bool IsOverBudget() const { return goals_ > kMaxGoals; }

 private:
  /// @brief A value that has to match. One component is a lane: the rest of its vector matches in the same way, `lane` of
  /// `width`. Several are a whole vector, an operand of an instruction that doesn't work on each component.
  struct Goal {
    const Node* node = nullptr;
    std::vector<Component> value;
    uint32_t lane = 0;
    uint32_t width = 1;
    uint32_t instruction = kNone;  ///< Known already, for the root.
  };

  /// @brief Goals are taken from the back. On success `captures` has the names of all of them.
  bool Solve(std::vector<Goal> goals, Captures& captures) {
    while (!goals.empty()) {
      if (++goals_ > kMaxGoals) return false;
      Goal goal = std::move(goals.back());
      goals.pop_back();
      const Node& node = *goal.node;
      if (goal.value.size() > 1) {
        if (!MatchVector(goal, captures)) return false;
        continue;
      }
      if (goal.instruction == kNone) goal.value[0] = Trace(std::move(goal.value[0]));
      const Component& value = goal.value[0];
      if (!node.match_capture.empty() && !IsCaptured(node.match_capture, goal, captures)) return false;
      if (node.any_constant && !ctx_.program.ConstantValue(value)) return false;
      if (node.constant && !IsConstant(*node.constant, goal)) return false;
      if (node.resource && !IsResource(node, goal)) return false;
      if (!node.capture.empty()) captures[node.capture] = {value};
      if (!node.alternatives.empty()) {
        return std::ranges::any_of(node.alternatives, [&](const Node& alternative) {
          Goal other = goal;
          other.node = &alternative;
          return SolveWith(goals, {std::move(other)}, captures);
        });
      }
      if (node.opcodes.empty()) continue;
      const uint32_t definition = goal.instruction != kNone ? goal.instruction : ctx_.program.FindDefinition(value.id);
      if (definition == kNone) return false;
      const Instruction& instruction = ctx_.program.Instructions()[definition];
      const InstructionInfo* info = FindInstructionInfo(instruction.opcode);
      if (info == nullptr || !std::ranges::contains(node.opcodes, instruction.opcode)) return false;
      if (value.path.size() > (info->Is(InstructionInfo::kPair) ? 2U : 1U) || info->FirstOperand() + node.operands.size() > instruction.operands.size()) return false;
      if (node.group_operation && instruction.operands[1] != static_cast<uint32_t>(*node.group_operation)) return false;
      std::vector<Goal> operands = MakeOperandGoals(node, goal, instruction, *info, false);
      const bool swaps = instruction.opcode == SpvOpVectorTimesScalar || info->Is(InstructionInfo::kSwaps);
      if (swaps && !node.operands.empty()) {
        return SolveWith(goals, std::move(operands), captures) || SolveWith(goals, MakeOperandGoals(node, goal, instruction, *info, true), captures);
      }
      std::ranges::move(operands, std::back_inserter(goals));
    }
    return true;
  }

  /// @brief Tries one of several ways. Its captures only stay when everything else matches too.
  bool SolveWith(std::vector<Goal> goals, std::vector<Goal> more, Captures& captures) {
    std::ranges::move(more, std::back_inserter(goals));
    Captures tried = captures;
    if (!Solve(std::move(goals), tried)) return false;
    captures = std::move(tried);
    return true;
  }

  [[nodiscard]] std::vector<Component> ComponentsOf(uint32_t id, const std::vector<uint32_t>& calls) const {
    std::vector<Component> components = ctx_.program.ComponentsOf(id);
    for (Component& component : components) component.calls = calls;
    return components;
  }

  Component Trace(Component component) {
    std::vector<Component> passed;
    component = ctx_.program.Trace(std::move(component), &passed);
    if (passed.empty()) return component;
    std::vector<Component>& aliases = ctx_.aliases[component];
    for (Component& alias : passed) {
      if (!std::ranges::contains(aliases, alias)) aliases.push_back(std::move(alias));
    }
    return component;
  }

  /// @brief In reverse, so the first is solved first: a `match_capture` can name what an earlier operand captures.
  std::vector<Goal> MakeOperandGoals(const Node& node, const Goal& goal, const Instruction& instruction, const InstructionInfo& info, bool swapped) const {
    const std::vector<uint32_t>& path = goal.value[0].path;
    const uint32_t index = path.empty() ? 0 : path[0];
    std::vector<Goal> goals;
    for (size_t i = node.operands.size(); i-- > 0;) {
      const uint32_t id = instruction.operands[info.FirstOperand() + (swapped && i < 2 ? 1 - i : i)];
      Goal operand{.node = &node.operands[i], .value = {}, .lane = goal.lane, .width = goal.width};
      if (info.Is(InstructionInfo::kEach)) {
        operand.value = {ctx_.program.ComponentOf(id, index)};
        operand.value[0].calls = goal.value[0].calls;
      } else {
        operand.value = ComponentsOf(id, goal.value[0].calls);
        if (operand.value.size() > 1) operand.lane = 0;
      }
      goals.push_back(std::move(operand));
    }
    return goals;
  }

  bool MatchVector(const Goal& goal, Captures& captures) {
    std::vector<Captures> lanes;
    for (uint32_t i = 0; i < goal.value.size(); ++i) {
      Captures lane = captures;
      if (!Solve({{.node = goal.node, .value = {goal.value[i]}, .lane = i, .width = static_cast<uint32_t>(goal.value.size())}}, lane)) return false;
      std::erase_if(lane, [&](const auto& entry) { return captures.contains(entry.first); });
      lanes.push_back(std::move(lane));
    }
    return Combine(lanes, captures);
  }

  /// @brief One component from each lane is a vector. What is a vector in the lanes already has to be the same in all.
  static bool Combine(const std::vector<Captures>& lanes, Captures& captures) {
    for (const auto& [name, first] : lanes[0]) {
      std::vector<Component> value;
      for (const Captures& lane : lanes) {
        const auto found = lane.find(name);
        if (found == lane.end() || (first.size() > 1 && found->second != first)) return false;
        if (first.size() == 1) value.push_back(found->second[0]);
      }
      if (first.size() > 1) value = first;
      captures[name] = std::move(value);
    }
    return true;
  }

  bool IsCaptured(const std::string& name, const Goal& goal, const Captures& captures) const {
    const std::vector<Component>* captured = nullptr;
    if (const auto local = captures.find(name); local != captures.end()) {
      captured = &local->second;
    } else if (const auto earlier = ctx_.captures.find(name); earlier != ctx_.captures.end()) {
      captured = &earlier->second.components;
    }
    if (captured == nullptr || (captured->size() != 1 && captured->size() != goal.width)) return false;
    const Component wanted = ctx_.program.Trace((*captured)[captured->size() == 1 ? 0 : goal.lane]);
    return wanted == goal.value[0];
  }

  bool IsResource(const Node& node, const Goal& goal) const {
    const auto read = ctx_.program.FindResource(goal.value[0]);
    if (!read || read->set != node.resource->set || read->binding != node.resource->binding) return false;
    if (node.offsets.empty()) return true;
    if (node.offsets.size() != 1 && node.offsets.size() != goal.width) return false;
    return read->offset && *read->offset == node.offsets[node.offsets.size() == 1 ? 0 : goal.lane];
  }

  bool IsConstant(const std::vector<double>& wanted, const Goal& goal) const {
    if (wanted.size() != 1 && wanted.size() != goal.width) return false;
    const Component& value = goal.value[0];
    const auto number = ctx_.program.ConstantValue(value);
    const auto shape = ctx_.program.ShapeOf(ctx_.program.TypeOf(value.id));
    return number && shape && SameConstant(ctx_.program.ScalarType(shape->scalar), *number, wanted[wanted.size() == 1 ? 0 : goal.lane]);
  }

  const MatchContext& ctx_;
  uint32_t goals_ = 0;
};

void CollectOpcodes(const Node& node, std::vector<uint32_t>& opcodes) {
  opcodes.insert(opcodes.end(), node.opcodes.begin(), node.opcodes.end());
  for (const Node& alternative : node.alternatives) opcodes.insert(opcodes.end(), alternative.opcodes.begin(), alternative.opcodes.end());
}

/// @brief The calls to look at an instruction in.
class Ways {
 public:
  explicit Ways(const MatchContext& ctx) : program_(ctx.program), output_(ctx.output) {
    if (output_ == nullptr) return;
    for (const auto& [value, merge] : output_->values) {
      auto& ways = by_value_[value.id];
      if (!std::ranges::contains(ways, value.calls)) ways.push_back(value.calls);
    }
  }

  /// @brief `matches` gets each of them. A match in any call is one, else each call has its own.
  template <typename Matches>
  void ForEach(uint32_t instruction, const Matches& matches) {
    if (output_ != nullptr) {
      for (const auto& calls : by_value_[program_.Instructions()[instruction].id]) matches(calls);
      return;
    }
    while (instruction > function_end_ || instruction < function_begin_) NextFunction(instruction);
    if (ways_.size() == 1) {
      matches(ways_[0]);
    } else if (!matches({})) {
      for (const auto& calls : ways_) matches(calls);
    }
  }

 private:
  void NextFunction(uint32_t instruction) {
    const auto instructions = program_.Instructions();
    function_begin_ = function_end_ = instruction;
    while (instructions[function_end_].opcode != SpvOpFunctionEnd) ++function_end_;
    ways_ = program_.CallsTo(instruction);
  }

  const ShaderProgram& program_;
  const OutputFlow* output_;
  std::unordered_map<uint32_t, std::vector<std::vector<uint32_t>>> by_value_;
  uint32_t function_begin_ = 0;
  uint32_t function_end_ = 0;
  std::vector<std::vector<uint32_t>> ways_;
};

}  // namespace

std::expected<std::vector<MatchResult>, std::string> FindMatches(const MatchPattern& pattern, const MatchContext& ctx) {
  const auto root = Resolve(pattern, ctx.variables);
  if (!root) return std::unexpected(root.error());
  std::vector<uint32_t> opcodes;
  CollectOpcodes(*root, opcodes);
  std::vector<MatchResult> matches;
  Matcher matcher(ctx);
  Ways ways(ctx);
  const auto instructions = ctx.program.Instructions();
  for (uint32_t i = 0; i < instructions.size(); ++i) {
    if (!std::ranges::contains(opcodes, instructions[i].opcode) || !ctx.program.IsReachable(i)) continue;
    matcher.StartBudget();
    ways.ForEach(i, [&](const std::vector<uint32_t>& calls) {
      MatchResult match;
      if (matcher.IsOverBudget() || !matcher.MatchRoot(*root, i, calls, match)) return false;
      matches.push_back(std::move(match));
      return true;
    });
    if (matcher.IsOverBudget()) return std::unexpected("the pattern has too many ways to match this module");
  }
  return matches;
}

std::expected<void, std::string> ValidateMatchOp(std::string_view op, size_t operands, bool captured, bool root, bool grouped) {
  size_t most = 0;
  const InstructionInfo* info = FindInstructionInfo(op);
  if (grouped && (info == nullptr || !info->HasGroupOperation())) return std::unexpected(std::format("'{}' has no group_operation", op));
  if (op == "constant") {
    if (root) return std::unexpected("a rule can't match just a constant");
  } else if (const Group* group = FindGroup(op)) {
    most = group->operands;
  } else {
    if (info == nullptr) return std::unexpected(std::format("unknown op '{}' (names are SPIR-V's without \"Op\", functions are \"GLSL.<Name>\")", op));
    if (IsFollowed(info->opcode)) {
      return std::unexpected(std::format("'{}' can't be matched: values are followed through it, so match what is behind it", op));
    }
    if ((!root || captured) && !info->operands.contains('r')) return std::unexpected(std::format("'{}' has no value to match or capture", op));
    most = CountOperands(*info);
  }
  if (operands > most) return std::unexpected(std::format("'{}' has {} operands that can be matched, not {}", op, most, operands));
  return {};
}

}  // namespace dxp::spirv::step::common
