#pragma once

#include <algorithm>
#include <cmath>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <dxp/spirv/Recipe.hpp>

#include "src/dxp/spirv/InstructionInfo.hpp"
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

/// @brief What a shader does: its outputs, and what it writes, exchanges and waits for, in this order.
inline std::vector<double> Observe(const Bytes& module, uint32_t seed) {
  std::vector<double> numbers;
  const auto program = ShaderProgram::FromBytes(module);
  try {
    Interpreter interpreter(*program, seed);
    for (const auto& [id, value] : interpreter.Run()) Flatten(value, numbers);
    for (const auto& event : interpreter.Events()) numbers.insert(numbers.end(), event.begin(), event.end());
  } catch (const std::exception& error) {
    Check(false, error.what());
  }
  return numbers;
}

inline bool IsClose(double a, double b) {
  return a == b || (std::isnan(a) && std::isnan(b)) || std::abs(a - b) <= 1e-4 * std::max({1.0, std::abs(a), std::abs(b)});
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

inline std::string TextOf(const Bytes& module) {
  std::string text;
  spvtools::SpirvTools tools(SPV_ENV_UNIVERSAL_1_6);
  Check(tools.Disassemble(ToWords(module), &text, SPV_BINARY_TO_TEXT_OPTION_NO_HEADER | SPV_BINARY_TO_TEXT_OPTION_FRIENDLY_NAMES), "a module has a text");
  return text;
}

/// @brief The rule changes the module to one that does the same as the wanted one, writes and barriers included. `shows`: the
/// difference can be observed, which it can't when it only gets into shared memory.
inline Bytes CheckDoes(const std::string& recipe, const Bytes& module, const Bytes& wanted, const std::string& what, const PatchOptions& options = {}, bool shows = true) {
  CheckValid(module, what);
  CheckValid(wanted, what + ", the wanted one");
  const auto report = Run(recipe, module, options);
  if (!report) return Check(false, what + ": " + report.error()), Bytes{};
  Check(report->modified, what + ": the rule matches");
  CheckValid(report->output_bytes, what);
  bool changed = false;
  bool same = true;
  for (uint32_t seed = 1; seed <= 8; ++seed) {
    const std::vector<double> numbers = Observe(wanted, seed);
    changed |= !std::ranges::equal(Observe(module, seed), numbers, IsClose);
    same &= std::ranges::equal(Observe(report->output_bytes, seed), numbers, IsClose);
  }
  Check(changed || !shows, what + ": the wanted module does something else");
  Check(same, what + ": it does what is wanted" + (same ? "" : "\n" + TextOf(report->output_bytes)));
  return report->output_bytes;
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

// ── The table of the docs ───────────────────────────────────────────────────

/// @brief The names of instructions that the third column of a table has, those `belongs` is true for.
template <typename Belongs>
std::set<std::string> NamesInTable(const std::filesystem::path& file, const Belongs& belongs) {
  std::set<std::string> names;
  std::istringstream lines(ReadText(file));
  for (std::string line; std::getline(lines, line);) {
    if (!line.starts_with("| ")) continue;
    size_t begin = 0;
    for (int cell = 0; cell < 2 && begin != std::string::npos; ++cell) begin = line.find("| ", begin + 1);
    if (begin == std::string::npos) continue;
    std::string word;
    for (const char letter : line.substr(begin + 2, line.find(" |", begin + 1) - begin - 2) + " ") {
      if (std::isalnum(static_cast<unsigned char>(letter)) != 0) {
        word += letter;
        continue;
      }
      if (letter == '(' && belongs(word)) names.insert(word);
      word.clear();
    }
  }
  return names;
}

/// @brief The docs have a recipe for all resource instructions that can be emitted, and for no other, and the tests use them.
template <typename Belongs>
void CheckTable(const std::filesystem::path& folder, const std::set<std::string>& tested, const Belongs& belongs) {
  std::set<std::string> emitted;
  const Bytes module = Assemble(Module(Color("OpStore %out %color\n")));
  const auto add = [&](const std::string& name) {
    if (!belongs(name)) return;
    const auto report = Run(Rule(kSum + "      emit: [{opcode: " + name + ", replace_captured: sum}]\n"), module);
    if (report || !report.error().contains("can't be emitted")) emitted.insert(name);
  };
  for (const dxp::spirv::InstructionInfo& info : dxp::spirv::GetInstructionInfos()) add(std::string(info.name));
  for (const std::string name : {"RawBufferLoad", "RawBufferStore"}) add(name);
  const std::set<std::string> documented = NamesInTable(folder.parent_path().parent_path().parent_path() / "docs" / "spirv_resources.md", belongs);
  Check(!emitted.empty(), "some instructions can be emitted");
  for (const std::string& name : emitted) {
    Check(documented.contains(name), name + " can be emitted, so it is in the table of the docs");
    Check(tested.contains(name), name + " can be emitted, so it has a case");
  }
  for (const std::string& name : documented) Check(emitted.contains(name), name + " is in the table of the docs, so it can be emitted");
}

/// @brief The opcodes in recipes.
inline void AddOpcodes(const std::string& text, std::set<std::string>& names) {
  const std::string key = "opcode: ";
  for (size_t at = text.find(key); at != std::string::npos; at = text.find(key, at + 1)) names.insert(text.substr(at + key.size(), text.find_first_of(",} \n]", at + key.size()) - at - key.size()));
}

// ── Modules of compilers ────────────────────────────────────────────────────

struct Change {
  std::string what;
  std::string with;
};

/// @brief A rule for a module that a compiler made, and the lines that a person would change in it.
struct OwnCase {
  std::string name;
  std::string file;
  std::string rules;
  std::vector<Change> changes;
  std::vector<Change> texts = {};  ///< A part of the result's text, and what it is for.
};

inline std::string OwnRule(const std::string& match, const std::string& emit, const std::string& mode = "replace") {
  return "  - kind: apply_rule\n    name: rule\n    rewrite_mode: " + mode + "\n    required: true\n    rule:\n      match: {" + match + "}\n      emit:\n        - {" + emit + "}\n";
}
inline std::string Steps(const std::string& steps, const std::string& added = "") {
  return "version: 1\nsteps:\n" + (added.empty() ? "" : "  - kind: add_resource\n    name: add\n" + added) + steps;
}

inline size_t Count(const std::string& text, const std::string& part) {
  size_t count = 0;
  for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++count;
  return count;
}

/// @brief The interpreter compares them, so the constants of a module don't have to be the same ones.
inline void CheckOwn(const std::vector<OwnCase>& cases, const std::filesystem::path& folder) {
  for (const OwnCase& test : cases) {
    const std::string text = ReadText(folder / (test.file + ".spvasm"));
    std::string wanted = text;
    for (const Change& change : test.changes) {
      Check(wanted.contains(change.what), test.name + ": the module has " + change.what);
      if (wanted.contains(change.what)) wanted = Replaced(wanted, change.what, change.with);
    }
    const bool is_new = test.file.starts_with("dxvk3") || test.file == "access_2" || test.file == "access_4";
    const spv_target_env version = is_new ? SPV_ENV_UNIVERSAL_1_6 : SPV_ENV_UNIVERSAL_1_3;
    const Bytes made = CheckDoes(Steps(test.rules, test.rules.contains("handle: s") ? "    samplers: [{handle: s, set: 9, binding: 2}]\n" : ""), Assemble(text, version), Assemble(wanted, version), test.name, {}, test.texts.empty());
    const std::string result = TextOf(made);
    for (const Change& part : test.texts) Check(std::to_string(Count(result, part.what)) == part.with, std::format("{}: {} times '{}', not {}", test.name, Count(result, part.what), part.what, part.with));
  }
}

}  // namespace spirv_test
