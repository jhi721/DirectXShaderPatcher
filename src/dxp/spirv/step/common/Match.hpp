#pragma once

#include <cstdint>
#include <expected>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "dxp/ExportTypes.hpp"
#include "dxp/spirv/ExecutionContext.hpp"
#include "dxp/spirv/step/common/OutputFlow.hpp"
#include "dxp/spirv/step/common/Rule.hpp"

namespace dxp::spirv::step::common {

/// @brief Values by capture name, a component each.
using Captures = std::map<std::string, std::vector<Component>>;

struct MatchResult {
  uint32_t root = 0;            ///< The instruction.
  std::vector<uint32_t> calls;  ///< As Component::calls. Empty also when it matches in any call.
  std::vector<uint32_t> lanes;  ///< The matched components of its result: with `feeds` only those that get there.
  Captures captures;
};

/// @brief What matching reads. It doesn't publish captures or change the module.
struct MatchContext {
  const ShaderProgram& program;
  const std::unordered_map<std::string, PrimitiveValue>& variables;
  const CaptureStore& captures;        ///< Of earlier steps.
  Aliases& aliases;                    ///< Gets those of the values that were looked at.
  const OutputFlow* output = nullptr;  ///< For a pattern with `feeds`.
};

/// @brief All matches in the order of the module.
std::expected<std::vector<MatchResult>, std::string> FindMatches(const MatchPattern& pattern, const MatchContext& ctx);

/// @brief Checks an `op` and its number of operands. `root`: for the instruction of a rule.
std::expected<void, std::string> ValidateMatchOp(std::string_view op, size_t operands, bool captured, bool root, bool grouped);

}  // namespace dxp::spirv::step::common
