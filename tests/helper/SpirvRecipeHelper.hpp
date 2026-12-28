#pragma once

#include <algorithm>
#include <cmath>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <dxp/spirv/Recipe.hpp>

#include "tests/helper/SpirvInterpreter.hpp"
#include "tests/helper/SpirvTestHelper.hpp"

// What the tests of SPIR-V recipes share: running a recipe, comparing what modules draw, and small modules to change.
namespace spirv_test {

using dxp::PatchOptions;
using dxp::RecipeReport;
using dxp::spirv::Recipe;
using dxp::spirv::ShaderProgram;

using Bytes = std::vector<uint8_t>;

inline std::string ReadText(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  Check(file.good(), path.string() + " is read");
  return {std::istreambuf_iterator<char>(file), {}};
}

// ── Recipes ───────────────────────────────────────────────────────────────────

/// @brief One rule, from its lines below `rule:`.
inline std::string Rule(const std::string& rule, const std::string& mode = "match_all", const std::string& env = "") {
  return "version: 1\n" + (env.empty() ? "" : "env: {" + env + "}\n") + "steps:\n  - kind: apply_rule\n    name: rule\n    match_mode: " + mode + "\n    rule:\n" + rule;
}

inline const std::string kSum = "      match: {opcode: FAdd, capture: sum, operands: [{capture: color}]}\n";

inline std::expected<RecipeReport, std::string> Run(const std::string& yaml, const Bytes& module, const PatchOptions& options = {}) {
  const auto recipe = Recipe::ParseFromText(yaml);
  if (!recipe) return std::unexpected("parse: " + recipe.error());
  return recipe->Execute(module, options);
}

inline uint32_t Matches(const RecipeReport& report, size_t step = 0) {
  return std::get<dxp::ApplyRuleResults>(report.steps.at(step).results).match_count;
}

inline RecipeReport Apply(const std::string& yaml, const Bytes& module, const std::string& what, uint32_t matches = 1, const PatchOptions& options = {}) {
  auto report = Run(yaml, module, options);
  Check(report.has_value(), what + ": " + (report ? "" : report.error()));
  if (!report) return {};
  Check(Matches(*report) == matches, std::format("{}: {} matches, not {}", what, Matches(*report), matches));
  Check(report->modified == (report->output_bytes != module), what + ": it is reported when the module changed");
  if (report->modified) CheckValid(report->output_bytes, what);
  return std::move(*report);
}

inline void CheckError(const std::string& yaml, const Bytes& module, std::string_view message) {
  const auto report = Run(yaml, module);
  Check(!report && report.error().contains(message), std::format("\"{}\" is the error, not \"{}\"", message, report ? "none" : report.error()));
}

// ── Pixels ────────────────────────────────────────────────────────────────────

inline void Flatten(const Value& value, std::vector<double>& numbers) {
  if (value.parts.empty()) numbers.push_back(value.number);
  for (const Value& part : value.parts) Flatten(part, numbers);
}

/// @brief The numbers of all outputs, in the order of their ids.
inline std::vector<double> Draw(const Bytes& module, uint32_t seed, bool clamps = true) {
  std::vector<double> numbers;
  const auto program = ShaderProgram::FromBytes(module);
  try {
    for (const auto& [id, value] : Interpreter(*program, seed, clamps).Run()) Flatten(value, numbers);
  } catch (const std::exception& error) {
    Check(false, error.what());
  }
  return numbers;
}

inline bool IsClose(double a, double b) {
  return (std::isnan(a) && std::isnan(b)) || std::abs(a - b) <= 1e-4 * std::max({1.0, std::abs(a), std::abs(b)});
}

/// @brief Compares the pixels of two modules. `expected` gets the old pixel, and the one without clamps.
template <typename Expected>
inline void CheckPixels(const Bytes& before, const Bytes& after, const std::string& what, const Expected& expected) {
  bool changed = false;
  for (uint32_t seed = 1; seed <= 24; ++seed) {
    const std::vector<double> old = Draw(before, seed);
    const std::vector<double> wanted = expected(old, Draw(before, seed, false));
    const std::vector<double> drawn = Draw(after, seed);
    changed |= !std::ranges::equal(old, wanted, IsClose);
    if (std::ranges::equal(drawn, wanted, IsClose)) continue;
    std::string text;
    for (size_t i = 0; i < wanted.size() && i < drawn.size(); ++i) text += std::format(" {}/{}", drawn[i], wanted[i]);
    Check(false, std::format("{}: pixel {} is right:{}", what, seed, text));
    return;
  }
  Check(changed, what + ": some pixels change");
}

// ── Modules ─────────────────────────────────────────────────────────────────

inline std::string Module(const std::string& body, const std::string& globals = "", const std::string& output = "%vec4", const std::string& functions = "") {
  return R"(OpCapability Shader
%glsl = OpExtInstImport "GLSL.std.450"
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %in %out %out1
OpExecutionMode %main OriginUpperLeft
OpDecorate %in Location 0
OpDecorate %out Location 0
OpDecorate %out1 Location 4
%void = OpTypeVoid
%main_type = OpTypeFunction %void
%bool = OpTypeBool
%int = OpTypeInt 32 1
%float = OpTypeFloat 32
%vec2 = OpTypeVector %float 2
%vec3 = OpTypeVector %float 3
%vec4 = OpTypeVector %float 4
%in_pointer = OpTypePointer Input %vec4
%n0 = OpConstant %int 0
%n1 = OpConstant %int 1
%n2 = OpConstant %int 2
%n3 = OpConstant %int 3
%f0 = OpConstant %float 0
%f1 = OpConstant %float 1
%f2 = OpConstant %float 2
%half = OpConstant %float 0.5
%tenth = OpConstant %float 0.1
%zero3 = OpConstantComposite %vec3 %f0 %f0 %f0
%one3 = OpConstantComposite %vec3 %f1 %f1 %f1
%zero4 = OpConstantComposite %vec4 %f0 %f0 %f0 %f0
%one4 = OpConstantComposite %vec4 %f1 %f1 %f1 %f1
%two2 = OpConstant %int 2
%targets = OpTypeArray %vec4 %two2
%out_pointer = OpTypePointer Output )"
         + output + R"(
%out_vec4 = OpTypePointer Output %vec4
%out_float = OpTypePointer Output %float
%local = OpTypePointer Function %vec4
%local_float = OpTypePointer Function %float
%in = OpVariable %in_pointer Input
%out = OpVariable %out_pointer Output
%out1 = OpVariable %out_vec4 Output
)" + globals
         + functions + R"(%main = OpFunction %void None %main_type
%entry = OpLabel
)" + body +
         R"(OpReturn
OpFunctionEnd
)";
}

/// @brief The module with a type that needs a capability.
inline std::string WithCapability(std::string module, const std::string& capability) {
  return module.insert(module.find("%glsl ="), "OpCapability " + capability + "\n");
}

inline std::string Replaced(std::string text, const std::string& what, const std::string& with) {
  return text.replace(text.find(what), what.size(), with);
}

/// @brief `body` with %color, a sum of the input with itself.
inline std::string Color(const std::string& body) {
  return "%input = OpLoad %vec4 %in\n%color = OpFAdd %vec4 %input %input\n" + body;
}

/// @brief Compares with a module that was written by hand, or by a compiler.
inline void CheckSame(const std::string& recipe, const Bytes& module, const Bytes& wanted, const std::string& what, const PatchOptions& options = {}, uint32_t matches = 1, size_t step = 0) {
  CheckValid(module, what);
  CheckValid(wanted, what + ", the wanted one");
  const auto report = Run(recipe, module, options);
  if (!report) return Check(false, what + ": " + report.error());
  Check(report->modified && Matches(*report, step) == matches, what + ": the rule matches");
  CheckValid(report->output_bytes, what);
  uint32_t seed = 0;
  CheckPixels(module, report->output_bytes, what, [&](const auto&, const auto&) { return Draw(wanted, ++seed); });
}

/// @brief One step that adds resources and an apply_rule step, from their lines.
inline std::string Additions(const std::string& added, const std::string& rule, const std::string& functions = "") {
  return "version: 1\nenv: {luma_set: 7}\nsteps:\n  - kind: add_resource\n    name: add\n" + added + functions + "  - kind: apply_rule\n    name: rule\n    rule:\n" + rule;
}

/// @brief `globals` need the decorations of the variables they add.
inline std::string Added(const std::string& body, const std::string& globals, const std::string& decorations, const std::string& interface = "") {
  return Replaced(Replaced(Module(Color(body), globals), "%void =", decorations + "%void ="), "%out1\n", "%out1" + interface + "\n");
}

}  // namespace spirv_test
