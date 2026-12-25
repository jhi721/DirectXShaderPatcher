// SPIR-V recipes: what rules match and make, in modules of DXC, glslang and DXVK and in ones written for a case. Results
// are validated, and run for a few pixels to compare what they draw.
//
// Optional second argument: a folder of modules (.spv) that the output rule and a few others run over, validated only.

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <dxp/spirv/Recipe.hpp>

#include "tests/helper/SpirvInterpreter.hpp"
#include "tests/helper/SpirvTestHelper.hpp"

using namespace spirv_test;
using dxp::PatchOptions;
using dxp::RecipeReport;
using dxp::spirv::Recipe;
using dxp::spirv::ShaderProgram;

namespace {

using Bytes = std::vector<uint8_t>;

std::string ReadText(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  Check(file.good(), path.string() + " is read");
  return {std::istreambuf_iterator<char>(file), {}};
}

// ── Recipes ─────────────────────────────────────────────────────────────────

// One rule, from its lines below `rule:`.
std::string Rule(const std::string& rule, const std::string& mode = "match_all", const std::string& env = "") {
  return "version: 1\n" + (env.empty() ? "" : "env: {" + env + "}\n") + "steps:\n  - kind: apply_rule\n    name: rule\n    match_mode: " + mode + "\n    rule:\n" + rule;
}

const std::string kUnclampRule = R"(      match: {op: saturate, capture: clamped, operands: [{capture: color}], feeds: {output: 0, components: xyz}}
      emit: [{capture: color, replace_captured: clamped}]
)";
const std::string kUnclamp = Rule(kUnclampRule);

std::expected<RecipeReport, std::string> Run(const std::string& yaml, const Bytes& module, const PatchOptions& options = {}) {
  const auto recipe = Recipe::ParseFromText(yaml);
  if (!recipe) return std::unexpected("parse: " + recipe.error());
  return recipe->Execute(module, options);
}

uint32_t Matches(const RecipeReport& report, size_t step = 0) {
  return std::get<dxp::ApplyRuleResults>(report.steps.at(step).results).match_count;
}

RecipeReport Apply(const std::string& yaml, const Bytes& module, const std::string& what, uint32_t matches = 1, const PatchOptions& options = {}) {
  auto report = Run(yaml, module, options);
  Check(report.has_value(), what + ": " + (report ? "" : report.error()));
  if (!report) return {};
  Check(Matches(*report) == matches, std::format("{}: {} matches, not {}", what, Matches(*report), matches));
  Check(report->modified == (report->output_bytes != module), what + ": it is reported when the module changed");
  if (report->modified) CheckValid(report->output_bytes, what);
  return std::move(*report);
}

void CheckError(const std::string& yaml, const Bytes& module, std::string_view message) {
  const auto report = Run(yaml, module);
  Check(!report && report.error().contains(message), std::format("\"{}\" is the error, not \"{}\"", message, report ? "none" : report.error()));
}

// ── Pixels ──────────────────────────────────────────────────────────────────

void Flatten(const Value& value, std::vector<double>& numbers) {
  if (value.parts.empty()) numbers.push_back(value.number);
  for (const Value& part : value.parts) Flatten(part, numbers);
}

// The numbers of all outputs, in the order of their ids.
std::vector<double> Draw(const Bytes& module, uint32_t seed, bool clamps = true) {
  std::vector<double> numbers;
  const auto program = ShaderProgram::FromBytes(module);
  try {
    for (const auto& [id, value] : Interpreter(*program, seed, clamps).Run()) Flatten(value, numbers);
  } catch (const std::exception& error) {
    Check(false, error.what());
  }
  return numbers;
}

bool IsClose(double a, double b) {
  return (std::isnan(a) && std::isnan(b)) || std::abs(a - b) <= 1e-4 * std::max({1.0, std::abs(a), std::abs(b)});
}

// Compares the pixels of two modules. `expected` gets the old pixel, and the one without clamps.
template <typename Expected>
void CheckPixels(const Bytes& before, const Bytes& after, const std::string& what, const Expected& expected) {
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

// RGB of the first output without clamps, the rest as it was.
std::vector<double> UnclampedRgb(const std::vector<double>& old, const std::vector<double>& unclamped) {
  std::vector<double> wanted = old;
  std::copy_n(unclamped.begin(), 3, wanted.begin());
  return wanted;
}

void CheckUnclamped(const std::string& text, const std::string& what, uint32_t matches = 1, const std::string& recipe = kUnclamp) {
  const Bytes module = Assemble(text);
  CheckValid(module, what);
  const RecipeReport report = Apply(recipe, module, what, matches);
  if (!report.output_bytes.empty()) CheckPixels(module, report.output_bytes, what, UnclampedRgb);
}

// ── Modules ─────────────────────────────────────────────────────────────────

std::string Module(const std::string& body, const std::string& globals = "", const std::string& output = "%vec4", const std::string& functions = "") {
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

// The module with a type that needs a capability.
std::string WithCapability(std::string module, const std::string& capability) {
  return module.insert(module.find("%glsl ="), "OpCapability " + capability + "\n");
}

std::string Replaced(std::string text, const std::string& what, const std::string& with) {
  return text.replace(text.find(what), what.size(), with);
}

// `body` with %color, a sum of the input with itself.
std::string Color(const std::string& body) {
  return "%input = OpLoad %vec4 %in\n%color = OpFAdd %vec4 %input %input\n" + body;
}

const std::string kWhole = Module(Color(R"(%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
OpStore %out %clamped
)"));

// ── The output rule ─────────────────────────────────────────────────────────

void CheckCompilers(const std::filesystem::path& folder) {
  struct Case {
    const char* file;
    uint32_t matches;
  };
  // DXVK has a clamp for each component. In case 2 of clamps.hlsl it does alpha too, in the others only RGB.
  for (const Case& it : {Case{"dxc_1", 1}, Case{"dxc_2", 1}, Case{"dxc_3", 1}, Case{"glslang_1", 1}, Case{"glslang_2", 1}, Case{"glslang_3", 1}, Case{"dxvk3_1", 3},
                         Case{"dxvk3_2", 3}, Case{"dxvk3_3", 3}}) {
    const std::string text = ReadText(folder / (std::string(it.file) + ".spvasm"));
    const char minor = text[text.find("Version: 1.") + 11];
    const Bytes module = Assemble(text, minor == '6' ? SPV_ENV_UNIVERSAL_1_6 : minor == '0' ? SPV_ENV_UNIVERSAL_1_0
                                                                                            : SPV_ENV_UNIVERSAL_1_3);
    const RecipeReport report = Apply(kUnclamp, module, it.file, it.matches);
    if (!report.output_bytes.empty()) CheckPixels(module, report.output_bytes, it.file, UnclampedRgb);
  }
}

void CheckFlows() {
  CheckUnclamped(kWhole, "a clamp of the whole vector keeps alpha's");
  CheckUnclamped(Module(Color(R"(%rgb = OpVectorShuffle %vec3 %color %color 0 1 2
%clamped = OpExtInst %vec3 %glsl NClamp %rgb %zero3 %one3
%w = OpCompositeExtract %float %color 3
%all = OpCompositeConstruct %vec4 %clamped %w
OpStore %out %all
)")),
                 "a clamp of RGB");
  CheckUnclamped(Module(Color(R"(%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
OpStore %out %clamped
%doubled = OpFMul %vec4 %clamped %color
OpStore %out1 %doubled
)")),
                 "what else uses the clamped value keeps it");
  CheckUnclamped(Module(Color(R"(%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
%swizzled = OpVectorShuffle %vec4 %clamped %clamped 2 3 1 0
OpStore %out %swizzled
)")),
                 "a swizzled clamp");
  CheckUnclamped(Module(Color(R"(%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
%x = OpCompositeExtract %float %clamped 0
%w = OpCompositeExtract %float %clamped 3
%green = OpAccessChain %out_float %out %n1
OpStore %out %color
OpStore %green %x
%alpha = OpAccessChain %out_float %out %n3
OpStore %alpha %w
)")),
                 "an output that is written in parts");
  const std::string condition = "%x = OpCompositeExtract %float %input 0\n%condition = OpFOrdGreaterThan %bool %x %half\n";
  CheckUnclamped(Module(Color(condition + R"(OpSelectionMerge %end None
OpBranchConditional %condition %then %else
%then = OpLabel
%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
OpBranch %end
%else = OpLabel
%other = OpFMul %vec4 %color %color
OpBranch %end
%end = OpLabel
%merged = OpPhi %vec4 %clamped %then %other %else
OpStore %out %merged
OpStore %out1 %merged
)")),
                 "a clamp in one branch, by a phi");
  CheckUnclamped(Module(Color(condition + R"(OpSelectionMerge %end None
OpBranchConditional %condition %then %end
%then = OpLabel
%y = OpCompositeExtract %float %input 1
%inner_condition = OpFOrdGreaterThan %bool %y %half
OpSelectionMerge %inner_end None
OpBranchConditional %inner_condition %inner %inner_end
%inner = OpLabel
%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
OpBranch %inner_end
%inner_end = OpLabel
%inner_merged = OpPhi %vec4 %input %then %clamped %inner
OpBranch %end
%end = OpLabel
%merged = OpPhi %vec4 %color %entry %inner_merged %inner_end
OpStore %out %merged
)")),
                 "a clamp in a branch in a branch");
  CheckUnclamped(Module("%value = OpVariable %local Function\n" + Color(condition + R"(OpStore %value %color
OpSelectionMerge %end None
OpBranchConditional %condition %then %end
%then = OpLabel
%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
OpStore %value %clamped
%green = OpAccessChain %local_float %value %n1
OpStore %green %half
OpBranch %end
%end = OpLabel
%merged = OpLoad %vec4 %value
OpStore %out %merged
OpStore %out1 %merged
)")),
                 "a clamp in one branch, by a variable");
  // Each round clamps what the last one left, plus a bit: only the last clamp is on the way to the output.
  const std::string loop = R"(%n = OpVariable %local_float Function
OpBranch %head
%head = OpLabel
%count = OpPhi %float %f0 %entry %count1 %next
%value = OpPhi %vec4 %color %entry %clamped %next
OpLoopMerge %end %next None
OpBranch %test
%test = OpLabel
%more = OpFOrdLessThan %bool %count %f2
OpBranchConditional %more %body %end
%body = OpLabel
%bigger = OpFAdd %vec4 %input %input
%clamped = OpExtInst %vec4 %glsl FClamp %bigger %zero4 %one4
OpBranch %next
%next = OpLabel
%count1 = OpFAdd %float %count %f1
OpBranch %head
%end = OpLabel
OpStore %out %value
)";
  std::string looped = Color(loop);
  looped.erase(looped.find("%n = "), looped.find("OpBranch %head") - looped.find("%n = "));
  CheckUnclamped(Module(looped), "a clamp in a loop, by a phi");
  CheckUnclamped(Module("%value = OpVariable %local Function\n%count = OpVariable %local_float Function\n" + Color(R"(OpStore %value %color
OpStore %count %f0
OpBranch %head
%head = OpLabel
OpLoopMerge %end %next None
OpBranch %test
%test = OpLabel
%n = OpLoad %float %count
%more = OpFOrdLessThan %bool %n %f2
OpBranchConditional %more %body %end
%body = OpLabel
%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
OpStore %value %clamped
OpBranch %next
%next = OpLabel
%n1f = OpFAdd %float %n %f1
OpStore %count %n1f
OpBranch %head
%end = OpLabel
%last = OpLoad %vec4 %value
OpStore %out %last
)")),
                 "a clamp in a loop, by a variable");
  const std::string array = Color(R"(%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
)");
  CheckUnclamped(Module(array + "%both = OpCompositeConstruct %targets %clamped %clamped\nOpStore %out %both\n", "", "%targets"), "the first of an array of outputs");
  CheckUnclamped(Module(array + "%first = OpAccessChain %out_vec4 %out %n0\nOpStore %first %clamped\n%second = OpAccessChain %out_vec4 %out %n1\nOpStore %second %clamped\n", "", "%targets"),
                 "the first of an array of outputs, one by one");

  const auto unchanged = [](const std::string& text, const std::string& what) { Apply(kUnclamp, Assemble(text), what, 0); };
  unchanged(Module(Color("%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4\nOpStore %out1 %clamped\n")), "another output");
  unchanged(Module(Color(R"(%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
%more = OpFAdd %vec4 %clamped %color
OpStore %out %more
)")),
            "a clamp before another calculation");
  unchanged(Module(Color("%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %color\nOpStore %out %clamped\n")), "a clamp to something else");
  unchanged(Module(Color("%most = OpCompositeConstruct %vec4 %f1 %f2 %f1 %f1\n%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %most\nOpStore %out %clamped\n")), "a clamp that has another end for one component");
  const std::string second = Module(Color("%clamped = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4\nOpStore %out %color\nOpStore %out1 %clamped\n"));
  unchanged(Replaced(second, "OpDecorate %out1 Location 4", "OpDecorate %out Index 0\nOpDecorate %out1 Location 0\nOpDecorate %out1 Index 1"), "the second source of the blending");
  const std::string alpha = Module(Color("%w = OpCompositeExtract %float %color 3\n%clamped = OpExtInst %float %glsl FClamp %w %f0 %f1\nOpStore %out %clamped\n"), "", "%float");
  unchanged(Replaced(alpha, "OpDecorate %out Location 0", "OpDecorate %out Location 0\nOpDecorate %out Component 3"), "an output that is only alpha");
  std::string vertex = kWhole;
  vertex.replace(vertex.find("Fragment"), 8, "Vertex");
  vertex.erase(vertex.find("OpExecutionMode"), vertex.find("OpDecorate") - vertex.find("OpExecutionMode"));
  unchanged(vertex, "a vertex shader");

  // Only what a rule asks for.
  std::string green = kUnclamp;
  green.replace(green.find("xyz"), 3, "y");
  const Bytes whole = Assemble(kWhole);
  CheckPixels(whole, Apply(green, whole, "one component").output_bytes, "one component", [](const auto& old, const auto& unclamped) {
    std::vector<double> wanted = old;
    wanted[1] = unclamped[1];
    return wanted;
  });
}

// ── Matching ────────────────────────────────────────────────────────────────

void CheckMatching() {
  // Alpha is another calculation, and with feeds only the other components have to match.
  CheckUnclamped(Module(Color(R"(%product = OpFMul %vec4 %color %color
%mixed = OpVectorShuffle %vec4 %product %color 0 1 2 7
%clamped = OpExtInst %vec4 %glsl FClamp %mixed %zero4 %one4
OpStore %out %clamped
)")),
                 "components of other calculations", 1, Replaced(kUnclamp, "[{capture: color}], feeds", "[{op: FMul, capture: color}], feeds"));
  const auto count = [](const std::string& match, const std::string& body, uint32_t matches, const std::string& what, const PatchOptions& options = {}) {
    const Bytes module = Assemble(Module(Color(body)));
    CheckValid(module, what);
    Apply(Rule("      match: " + match + "\n"), module, what, matches, options);
  };
  count("{op: saturate, operands: [{op: FAdd}]}", "%a = OpExtInst %vec4 %glsl FMax %zero4 %color\n%b = OpExtInst %vec4 %glsl FMin %one4 %a\nOpStore %out %b\n", 1, "min(1, max(0, x)) is a saturate");
  count("{op: saturate, operands: [{op: FAdd}]}", "%a = OpExtInst %vec4 %glsl NMin %color %one4\n%b = OpExtInst %vec4 %glsl NMax %a %zero4\nOpStore %out %b\n", 1, "max(min(x, 1), 0) is a saturate");
  count("{op: saturate}", "%a = OpExtInst %vec4 %glsl FMax %color %one4\n%b = OpExtInst %vec4 %glsl FMin %a %zero4\nOpStore %out %b\n", 0, "min(max(x, 1), 0) isn't");
  count("{op: saturate}", "%a = OpExtInst %vec4 %glsl FMax %color %input\n%b = OpExtInst %vec4 %glsl FMin %a %one4\nOpStore %out %b\n", 0, "min(max(x, y), 1) isn't");
  const std::string sum = "%product = OpFMul %vec4 %color %input\n%sum = OpFAdd %vec4 %input %product\nOpStore %out %sum\n";
  count("{op: mad, operands: [{op: FAdd}, {op: Load}, {op: Load}]}", sum, 1, "a + b * c is a mad");
  count("{op: mad, operands: [{op: Load, capture: x}, {op: FAdd}, {match_capture: x}]}", sum, 1, "its factors can change places");
  count("{op: mad, operands: [{op: Load}, {op: Load}]}", sum, 0, "both factors have to match");
  count("{op: mad, operands: [{op: Load}, {op: FAdd}]}", "%sum = OpExtInst %vec4 %glsl Fma %color %input %one4\nOpStore %out %sum\n", 1, "Fma is a mad");
  const std::string scaled = "%scaled = OpVectorTimesScalar %vec4 %color %half\nOpStore %out %scaled\n";
  count("{op: FMul, operands: [{constant: 0.5}, {op: FAdd}]}", scaled, 1, "a vector times a scalar is an FMul");
  count("{op: FMul, operands: [{constant: 0.5}, {constant: 0.5}]}", scaled, 0, "a constant is one operand");
  count("{op: VectorTimesScalar, operands: [{op: FAdd}, {op: constant}]}", scaled, 1, "any constant");
  count("{op: FSub, operands: [{op: FAdd}, {op: Load}]}", "%sub = OpFSub %vec4 %color %input\nOpStore %out %sub\n", 1, "operands in order");
  count("{op: FSub, operands: [{op: Load}, {op: FAdd}]}", "%sub = OpFSub %vec4 %color %input\nOpStore %out %sub\n", 0, "operands of a difference can't change places");
  count("{op: FSub, operands: [{op: constant}]}", "%sub = OpFSub %vec4 %color %input\nOpStore %out %sub\n", 0, "a calculated value isn't a constant");
  count("{op: FMul, operands: [{}, {constant: 0.1}]}", "%scaled = OpVectorTimesScalar %vec4 %color %tenth\nOpStore %out %scaled\n", 1, "a constant that a float doesn't have exactly");
  count("{op: saturate}", "OpStore %out %color\nOpReturn\n%dead = OpLabel\n%a = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4\nOpStore %out %a\n", 0, "code that is never reached");
  count("{op: FMul, operands: [{capture: x}, {match_capture: x}]}", "%square = OpFMul %vec4 %color %color\n%product = OpFMul %vec4 %color %input\n%all = OpFAdd %vec4 %square %product\nOpStore %out %all\n", 1,
        "a square");
  // Each component of the square is taken apart and calculated alone.
  count("{op: FDiv, operands: [{op: FMul, operands: [{capture: x}, {match_capture: x}]}, {constant: [1, 2]}]}",
        R"(%x = OpCompositeExtract %float %color 0
%y = OpCompositeExtract %float %color 1
%xx = OpFMul %float %x %x
%yy = OpFMul %float %y %y
%squares = OpCompositeConstruct %vec2 %xx %yy
%divisor = OpCompositeConstruct %vec2 %f1 %f2
%quotient = OpFDiv %vec2 %squares %divisor
%all = OpCompositeConstruct %vec4 %quotient %f0 %f0
OpStore %out %all
)",
        1, "a vector of scalar calculations, and a constant for each component");
  const std::string dot = R"(%rgb = OpVectorShuffle %vec3 %color %color 0 1 2
%weights = OpCompositeConstruct %vec3 %half %f1 %f2
%y = OpDot %float %weights %rgb
%all = OpVectorTimesScalar %vec4 %color %y
OpStore %out %all
)";
  count("{op: Dot, operands: [{op: FAdd, capture: rgb}, {constant: [0.5, 1, 2]}]}", dot, 1, "a dot product with its weights");
  count("{op: Dot, operands: [{op: FAdd}, {constant: [0.5, 1, 1]}]}", dot, 0, "other weights");
  count("{op: Dot, operands: [{op: FAdd}, {constant: [0.5, 1]}]}", dot, 0, "too few weights");
  count("{op: FMul, operands: [{op: FAdd, capture: color}, {op: Dot, operands: [{match_capture: color}]}]}", dot, 0, "a vector of 4 isn't one of 3");
  count("{op: FMul, operands: [{op: FAdd}, {op: Dot, operands: [{op: FAdd, capture: rgb}, {}]}]}", dot, 1, "a vector inside of a component's calculation");
  const std::string dots = R"(%rgb = OpVectorShuffle %vec3 %color %color 0 1 2
%rgb2 = OpVectorShuffle %vec3 %input %input 0 1 2
%y = OpDot %float %rgb %one3
%y2 = OpDot %float %rgb2 %rgb
%both = OpCompositeConstruct %vec2 %y %y2
%quotient = OpFDiv %vec2 %both %both
%all = OpCompositeConstruct %vec4 %quotient %f0 %f0
OpStore %out %all
)";
  count("{op: FDiv, operands: [{op: Dot, operands: [{}]}]}", dots, 1, "a dot product for each component");
  count("{op: FDiv, operands: [{op: Dot, operands: [{capture: x}]}]}", dots, 0, "a captured vector has to be the same for each component");
  const std::string halves = WithCapability(Module(Color(R"(%x = OpCompositeExtract %float %color 0
%small = OpFConvert %half_type %x
%scaled = OpFMul %half_type %small %half_tenth
%large = OpFConvert %float %scaled
%all = OpCompositeConstruct %vec4 %large %large %large %large
OpStore %out %all
)"),
                                                   "%half_type = OpTypeFloat 16\n%half_tenth = OpConstant %half_type 0.1\n"),
                                            "Float16");
  const Bytes halves_module = Assemble(halves);
  CheckValid(halves_module, "16 bit floats");
  Apply(Rule("      match: {op: FMul, operands: [{}, {constant: 0.1}]}\n"), halves_module, "a constant in 16 bits");
  // x + x, 25 times. Which of the two is tried first doesn't matter, so a pattern has 2^25 ways not to match.
  std::string doubled = "%s0 = OpFAdd %vec4 %color %color\n";
  std::string pattern = "{constant: 7}";
  for (int i = 1; i <= 25; ++i) {
    doubled += std::format("%s{} = OpFAdd %vec4 %s{} %s{}\n", i, i - 1, i - 1);
    pattern = "{op: FAdd, operands: [" + pattern + "]}";
  }
  CheckError(Rule("      match: " + pattern + "\n"), Assemble(Module(Color(doubled + "OpStore %out %s25\n"))), "too many ways to match");

  PatchOptions options;
  options.SetEnv("factor", 0.5);
  count("{op: FMul, operands: [{constant: factor}]}", scaled, 1, "a constant of the env", options);
  options.SetEnv("factor", 0.25);
  count("{op: FMul, operands: [{constant: factor}]}", scaled, 0, "another constant of the env", options);
  count("{op: Load, capture: x}", "OpStore %out %color\n", 1, "a load of an input");
  count("{op: Store}", "OpStore %out %color\n", 1, "an instruction without a value");

  const std::string clamps = R"(%a = OpExtInst %vec4 %glsl FClamp %color %zero4 %one4
%b = OpExtInst %vec4 %glsl FClamp %input %zero4 %one4
%c = OpFAdd %vec4 %a %b
OpStore %out %c
)";
  const Bytes two = Assemble(Module(Color(clamps)));
  const std::string all = "      match: {op: saturate, capture: clamped, operands: [{capture: color}]}\n      emit: [{capture: color, replace_captured: clamped}]\n";
  const auto clamped = [](const Bytes& module) {
    return std::ranges::count(ShaderProgram::FromBytes(module)->Instructions(), dxp::spirv::kGlsl | GLSLstd450FClamp, &dxp::spirv::Instruction::opcode);
  };
  Check(clamped(Apply(Rule(all), two, "both clamps", 2).output_bytes) == 0, "match_all changes both");
  const Bytes first = Apply(Rule(all, "first"), two, "the first clamp").output_bytes;
  const Bytes last = Apply(Rule(all, "last"), two, "the last clamp").output_bytes;
  Check(clamped(first) == 1 && clamped(last) == 1 && first != last, "first and last change one each");
}

// ── Emission ────────────────────────────────────────────────────────────────

void CheckEmission() {
  const std::string power = Module(Color(R"(%positive = OpExtInst %vec4 %glsl FAbs %color
%twos = OpCompositeConstruct %vec4 %f2 %f2 %f2 %f2
%power = OpExtInst %vec4 %glsl Pow %positive %twos
OpStore %out %power
)"));
  const auto apply = [](const std::string& text, const std::string& rule, const std::string& what, const auto& pixel, const PatchOptions& options = {}) {
    const Bytes module = Assemble(text);
    const RecipeReport report = Apply(Rule(rule), module, what, 1, options);
    if (!report.output_bytes.empty()) {
      CheckPixels(module, report.output_bytes, what, [&](std::vector<double> old, const auto&) {
        pixel(old);
        return old;
      });
    }
    return report;
  };
  const auto each = [](const auto& change) {
    return [change](std::vector<double>& pixel) { std::for_each_n(pixel.begin(), 4, [&](double& x) { x = static_cast<float>(change(x)); }); };
  };
  const std::string match = "      match: {op: GLSL.Pow, capture: power, operands: [{capture: x}, {constant: 2}]}\n";
  apply(power, match + "      emit: [{op: GLSL.Exp2, operands: [{op: FMul, operands: [{op: GLSL.Log2, operands: [{capture: x}]}, {constant: 4}]}], replace_captured: power}]\n", "x ^ 4 instead of x ^ 2",
        each([](double x) { return x * x; }));
  apply(power, match + "      emit: [{op: FAdd, operands: [{capture: power}, {constant: [0, 1, 2, 3]}], replace_captured: power}]\n", "an offset for each component",
        [](std::vector<double>& pixel) {
          for (int i = 0; i < 4; ++i) pixel[i] += i;
        });
  PatchOptions options;
  options.SetEnv("gain", 3.0);
  apply(power, match + "      emit: [{op: FMul, operands: [{constant: gain}, {capture: power}], replace_captured: power}]\n", "a factor of the env", each([](double x) { return x * 3.0; }), options);
  const auto count = [](const RecipeReport& report, uint32_t opcode) {
    return report.output_bytes.empty() ? -1 : std::ranges::count(ShaderProgram::FromBytes(report.output_bytes)->Instructions(), opcode, &dxp::spirv::Instruction::opcode);
  };
  const RecipeReport clamp = apply(power, match + "      emit: [{op: saturate, operands: [{capture: power}], replace_captured: power}]\n", "a new clamp", each([](double x) { return std::clamp(x, 0.0, 1.0); }));
  Check(count(clamp, dxp::spirv::kGlsl | GLSLstd450NClamp) == 1, "a new clamp makes 0 of NaN");
  const RecipeReport same = apply(power, match + "      emit: [{op: FAdd, operands: [{op: Bitcast, type: F32, operands: [{capture: power}]}, {constant: 1}], replace_captured: power}]\n", "a cast to the same type",
                                  each([](double x) { return x + 1.0; }));
  Check(count(same, SpvOpBitcast) == 0, "a cast to the same type is none");
  apply(power, match + "      emit: [{op: mad, operands: [{capture: power}, {constant: 2}, {constant: 1}], replace_captured: power}]\n", "a new mad", each([](double x) { return (x * 2.0) + 1.0; }));
  apply(power, match + "      emit: [{constant: 0.5, type: F32, replace_captured: power}]\n", "a constant", each([](double) { return 0.5; }));
  apply(power, match + R"(      emit:
        - {name: big, op: FOrdGreaterThan, operands: [{capture: power}, {constant: 1}]}
        - {op: Select, operands: [{capture: big}, {constant: 1}, {capture: power}], replace_captured: power}
)",
        "a named comparison and a select", each([](double x) { return std::min(x, 1.0); }));
  apply(power, match + "      emit: [{op: ConvertUToF, type: F32, operands: [{op: ConvertFToU, type: U32, operands: [{capture: power}]}], replace_captured: power}]\n", "a type the module doesn't have",
        each([](double x) { return std::trunc(x); }));
  apply(power, match + "      emit: [{op: Dot, operands: [{capture: power}, {constant: [1, 0, 1, 0]}], replace_captured: power}]\n", "one number for all components", [](std::vector<double>& pixel) {
    const double sum = static_cast<float>(pixel[0] + pixel[2]);
    std::fill_n(pixel.begin(), 4, sum);
  });

  const auto compare = [](const std::string& recipe, const std::string& before, const std::string& after, const std::string& what) {
    const Bytes module = Assemble(Module(Color(before)));
    const Bytes wanted = Assemble(Module(Color(after)));
    CheckValid(module, what);
    const RecipeReport report = Apply(recipe, module, what);
    uint32_t seed = 0;
    if (!report.output_bytes.empty()) CheckPixels(module, report.output_bytes, what, [&](const auto&, const auto&) { return Draw(wanted, ++seed); });
  };
  const std::string phis = R"(%x = OpCompositeExtract %float %input 0
%condition = OpFOrdGreaterThan %bool %x %half
OpSelectionMerge %end None
OpBranchConditional %condition %then %end
%then = OpLabel
OpBranch %end
%end = OpLabel
%a = OpPhi %vec4 %color %entry %input %then
%b = OpPhi %vec4 %input %entry %color %then
)";
  compare(Rule("      match: {op: Phi, capture: a}\n      emit: [{op: FAdd, operands: [{capture: a}, {constant: 1}], replace_captured: a}]\n", "first"), phis + "OpStore %out %a\nOpStore %out1 %b\n",
          phis + "%more = OpFAdd %vec4 %a %one4\nOpStore %out %more\nOpStore %out1 %b\n", "a value that comes from two blocks");
  // Only the second order of the factors fits, so the vector captured while trying the first one must be forgotten.
  const std::string dots = R"(%rgb = OpVectorShuffle %vec3 %color %color 0 1 2
%rgb2 = OpVectorShuffle %vec3 %input %input 1 2 3
%rgb3 = OpVectorShuffle %vec3 %color %color 1 2 3
%y = OpDot %float %rgb %one3
%y2 = OpDot %float %rgb2 %rgb3
%product = OpFMul %float %y %y2
)";
  compare(Rule(R"(      match: {op: FMul, capture: product, operands: [{op: Dot, operands: [{capture: v}, {}]}, {op: Dot, operands: [{}, {constant: 1}]}]}
      emit: [{op: Dot, operands: [{capture: v}, {constant: 1}], replace_captured: product}]
)"),
          dots + "%all = OpCompositeConstruct %vec4 %product %product %product %product\nOpStore %out %all\n",
          dots + "%sum = OpDot %float %rgb2 %one3\n%all = OpCompositeConstruct %vec4 %sum %sum %sum %sum\nOpStore %out %all\n", "factors that only fit the other way");
  // The first rule leaves the captured value without a use.
  const std::string squares = "%positive = OpExtInst %vec4 %glsl FAbs %color\n%square = OpFMul %vec4 %positive %positive\n%sum = OpFAdd %vec4 %square %one4\n";
  compare(Rule("      match: {op: FMul, capture: square, operands: [{op: GLSL.FAbs, capture: positive}]}\n      emit: [{constant: 0, type: F32, replace_captured: square}]\n") + "  - kind: apply_rule\n    name: again\n    rule:\n      match: {op: FAdd, capture: sum, operands: [{constant: 1}]}\n      emit: [{capture: positive, replace_captured: sum}]\n",
          squares + "OpStore %out %sum\n", squares + "OpStore %out %positive\n", "a captured value that nothing uses anymore");

  // A captured value behind the matched instruction is replaced, for its other use too.
  const std::string nested = Color(R"(%scaled = OpFMul %vec4 %color %color
%sum = OpFAdd %vec4 %scaled %one4
OpStore %out %sum
OpStore %out1 %scaled
)");
  std::string wanted = nested;
  wanted.replace(wanted.find("OpFMul"), std::string("OpFMul %vec4 %color %color").size(), "OpCopyObject %vec4 %color");
  const Bytes nested_module = Assemble(Module(nested));
  const Bytes wanted_module = Assemble(Module(wanted));
  const RecipeReport report = Apply(Rule(R"(      match: {op: FAdd, operands: [{op: FMul, capture: square, operands: [{capture: x}, {match_capture: x}]}, {constant: 1}]}
      emit: [{capture: x, replace_captured: square}]
)"),
                                    nested_module, "a nested value");
  uint32_t seed = 0;
  CheckPixels(nested_module, report.output_bytes, "a nested value", [&](const auto&, const auto&) { return Draw(wanted_module, ++seed); });
}

// ── Steps ───────────────────────────────────────────────────────────────────

const std::string kTwoRules = R"(version: 3
env: {enabled: true}
meta: {name: Two rules}
steps:
  - kind: apply_rule
    name: find
    required: false
    rule:
      match: {op: GLSL.FAbs, operands: [{capture: color}]}
  - kind: apply_rule
    name: change
    condition: {and: [{is: find}, {is: enabled}]}
    rule:
      match: {op: FMul, capture: product}
      emit: [{capture: color, replace_captured: product}]
)";

void CheckSteps() {
  const std::string body = "%positive = OpExtInst %vec4 %glsl FAbs %color\n%product = OpFMul %vec4 %positive %positive\nOpStore %out %product\n";
  const Bytes module = Assemble(Module(Color(body)));
  const Bytes sum = Assemble(Module(Color("OpStore %out %color\n")));
  {
    const auto recipe = Recipe::ParseFromText(kTwoRules);
    Check(recipe && recipe->GetVersion() == 3 && recipe->GetStepCount() == 2 && recipe->GetMeta().has_value(), "version, steps and meta of a recipe");
    const auto report = recipe->Execute(module);
    Check(report && report->modified && report->steps.size() == 2 && report->output_container.format == "SPIR-V", "a value of an earlier step is used");
    if (report) {
      CheckValid(report->output_bytes, "a value of an earlier step");
      uint32_t seed = 0;
      CheckPixels(module, report->output_bytes, "a value of an earlier step", [&](const auto&, const auto&) { return Draw(sum, ++seed); });
      Check(std::ranges::count(ShaderProgram::FromBytes(report->output_bytes)->Instructions(), dxp::spirv::kGlsl | GLSLstd450FAbs, &dxp::spirv::Instruction::opcode) == 0,
            "what nothing uses anymore is gone");
    }
    PatchOptions options;
    options.SetEnv("enabled", false);
    const auto off = recipe->Execute(module, options);
    Check(off && !off->modified && off->output_bytes == module && off->steps.size() == 1, "a condition on the env skips a step");
    const auto none = recipe->Execute(sum);
    Check(none && !none->modified && !none->steps[0].success, "a rule without a match is reported");
    const auto skipped = recipe->Execute(Assemble(Module(Color("%product = OpFMul %vec4 %color %input\nOpStore %out %product\n"))));
    Check(skipped && !skipped->modified && skipped->steps.size() == 1, "a rule without a match is a false condition");
  }
  {
    // The captured value is calculated in one branch, the rule changes something after both.
    const Bytes branch = Assemble(Module(Color(R"(%x = OpCompositeExtract %float %input 0
%condition = OpFOrdGreaterThan %bool %x %half
OpSelectionMerge %end None
OpBranchConditional %condition %then %end
%then = OpLabel
%positive = OpExtInst %vec4 %glsl FAbs %color
%other = OpFAdd %vec4 %positive %one4
OpStore %out1 %other
OpBranch %end
%end = OpLabel
%product = OpFMul %vec4 %input %input
OpStore %out %product
)")));
    std::string other = kTwoRules;
    other.replace(other.find("GLSL.FAbs, operands: [{capture: color}]"), 39, "GLSL.FAbs, capture: color");
    CheckError(other, branch, "'color' isn't calculated on every way");
  }
  {
    const Bytes two = Assemble(Module(Color(R"(%a = OpExtInst %vec4 %glsl FAbs %color
%b = OpExtInst %vec4 %glsl FAbs %input
%product = OpFMul %vec4 %a %b
OpStore %out %product
)")));
    std::string all = kTwoRules;
    all.replace(all.find("    required: false\n"), 20, "    required: false\n    match_mode: match_all\n");
    CheckError(all, two, "'color' was captured several times");
  }
  {
    const std::string counts = R"(version: 1
steps:
  - {kind: check_shader_version, name: version, major: 1, minor: 3, required: false}
  - {kind: check_opcode_count, name: ops, opcodes: [FMul, GLSL.FAbs, FDiv]}
  - {kind: check_resource_count, name: resources}
  - kind: apply_rule
    name: rule
    condition: {and: [{is: version}, {is: ops.FMul}, {eq: {lhs: ops.FMul, rhs: ops.GLSL.FAbs}}, {is: ops.FDiv, not: true}, {is: resources.total, not: true}]}
    rule: {match: {op: FMul}}
)";
    const auto report = Run(counts, module);
    Check(report && report->steps.size() == 4 && !report->modified, "conditions on counted instructions and the version" + (report ? "" : ": " + report.error()));
    const auto newer = Run(Replaced(counts, "minor: 3", "minor: 5"), module);
    Check(newer && newer->steps.size() == 3, "another version is a false condition");
  }
  {
    // Every rule of a recipe has to work on what the ones before it made.
    const Bytes clamps = Assemble(kWhole);
    const RecipeReport report = Apply(kUnclamp + "  - kind: apply_rule\n    name: again\n    rule:\n      match: {op: FAdd, capture: sum, operands: [{capture: a}]}\n      emit: [{op: FMul, operands: [{capture: sum}, {constant: 2}], replace_captured: sum}]\n", clamps, "two rules");
    CheckPixels(clamps, report.output_bytes, "two rules", [](const auto&, const auto& unclamped) {
      std::vector<double> wanted = unclamped;
      for (double& x : wanted) x *= 2.0;
      wanted[3] = std::clamp(wanted[3], 0.0, 1.0);
      return wanted;
    });
  }
}

void CheckResources(const std::filesystem::path& folder) {
  const Bytes module = Assemble(ReadText(folder / "dxc_3.spvasm"));
  const auto report = Run("version: 1\nsteps: [{kind: check_resource_count, name: count}]\n", module);
  if (!report) return Check(false, report.error());
  const auto& counts = std::get<dxp::CheckResourceCountResults>(report->steps[0].results);
  Check(counts.textures == 1 && counts.samplers == 1 && counts.cbuffers == 1 && counts.uavs == 0 && counts.total == 3, "the resources are counted");

  const std::string kinds = Replaced(Module("", R"(%image = OpTypeImage %float 2D 0 0 0 1 Unknown
%images = OpTypeArray %image %two2
%storage_image = OpTypeImage %float 2D 0 0 0 2 Rgba8
%numbers = OpTypeRuntimeArray %float
%block = OpTypeStruct %numbers
%old_block = OpTypeStruct %numbers
%images_pointer = OpTypePointer UniformConstant %images
%storage_image_pointer = OpTypePointer UniformConstant %storage_image
%block_pointer = OpTypePointer StorageBuffer %block
%old_block_pointer = OpTypePointer Uniform %old_block
%t0 = OpVariable %images_pointer UniformConstant
%u0 = OpVariable %storage_image_pointer UniformConstant
%u1 = OpVariable %block_pointer StorageBuffer
%u2 = OpVariable %old_block_pointer Uniform
)"),
                                     "%void =", R"(OpDecorate %numbers ArrayStride 4
OpMemberDecorate %block 0 Offset 0
OpDecorate %block Block
OpMemberDecorate %old_block 0 Offset 0
OpDecorate %old_block BufferBlock
%void =)");
  const auto more = Run("version: 1\nsteps: [{kind: check_resource_count, name: count}]\n", Assemble(kinds));
  if (!more) return Check(false, more.error());
  const auto& others = std::get<dxp::CheckResourceCountResults>(more->steps[0].results);
  Check(others.textures == 1 && others.uavs == 3 && others.cbuffers == 0 && others.total == 4, "arrays, and storage images and buffers");
}

// ── Added resources and functions ───────────────────────────────────────────

// Compares with a module that was written by hand, or by a compiler.
void CheckSame(const std::string& recipe, const Bytes& module, const Bytes& wanted, const std::string& what, const PatchOptions& options = {}, uint32_t matches = 1, size_t step = 0) {
  CheckValid(module, what);
  CheckValid(wanted, what + ", the wanted one");
  const auto report = Run(recipe, module, options);
  if (!report) return Check(false, what + ": " + report.error());
  Check(report->modified && Matches(*report, step) == matches, what + ": the rule matches");
  CheckValid(report->output_bytes, what);
  uint32_t seed = 0;
  CheckPixels(module, report->output_bytes, what, [&](const auto&, const auto&) { return Draw(wanted, ++seed); });
}

// One step that adds resources and an apply_rule step, from their lines.
std::string Additions(const std::string& added, const std::string& rule, const std::string& functions = "") {
  return "version: 1\nenv: {luma_set: 7}\nsteps:\n  - kind: add_resource\n    name: add\n" + added + functions + "  - kind: apply_rule\n    name: rule\n    rule:\n" + rule;
}

const std::string kSettings = R"(    cbuffers:
      - handle: settings
        set: luma_set
        binding: 13
        type: Settings
        fields: [{name: gain, type: F32}, {name: tint, type: F32, width: 3}, {name: mode, type: U32, offset: 32}]
)";
const std::string kLut = R"(    textures: [{handle: lut, set: luma_set, binding: 45, kind: Texture3D}]
    samplers: [{handle: linear_clamp, set: luma_set, binding: 33}]
)";
const std::string kSum = "      match: {op: FAdd, capture: sum, operands: [{capture: color}]}\n";

// `globals` need the decorations of the variables they add.
std::string Added(const std::string& body, const std::string& globals, const std::string& decorations, const std::string& interface = "") {
  return Replaced(Replaced(Module(Color(body), globals), "%void =", decorations + "%void ="), "%out1\n", "%out1" + interface + "\n");
}

void CheckAdditions(const std::filesystem::path& folder) {
  const std::string plain = Module(Color("OpStore %out %color\n"));
  const Bytes module = Assemble(plain);
  {
    const std::string recipe = Additions(kSettings, kSum + R"(      emit:
        - {name: scaled, op: FMul, operands: [{capture: sum}, {resource: settings, field: gain}]}
        - {name: tinted, op: FMul, operands: [{capture: scaled, components: zyx}, {resource: settings, field: tint}]}
        - {name: mode, op: ConvertUToF, type: F32, operands: [{resource: settings, field: mode}]}
        - {op: CompositeConstruct, operands: [{capture: tinted}, {capture: mode}], replace_captured: sum}
)");
    const std::string globals = R"(%uint = OpTypeInt 32 0
%settings = OpTypeStruct %float %vec3 %uint
%settings_pointer = OpTypePointer Uniform %settings
%u_float = OpTypePointer Uniform %float
%u_vec3 = OpTypePointer Uniform %vec3
%u_uint = OpTypePointer Uniform %uint
%buffer = OpVariable %settings_pointer Uniform
)";
    const std::string wanted = Added(R"(%gain_pointer = OpAccessChain %u_float %buffer %n0
%gain = OpLoad %float %gain_pointer
%tint_pointer = OpAccessChain %u_vec3 %buffer %n1
%tint = OpLoad %vec3 %tint_pointer
%mode_pointer = OpAccessChain %u_uint %buffer %n2
%mode = OpLoad %uint %mode_pointer
%scaled = OpVectorTimesScalar %vec4 %color %gain
%swizzled = OpVectorShuffle %vec3 %scaled %scaled 2 1 0
%tinted = OpFMul %vec3 %swizzled %tint
%number = OpConvertUToF %float %mode
%all = OpCompositeConstruct %vec4 %tinted %number
OpStore %out %all
)",
                                     globals, R"(OpDecorate %settings Block
OpMemberDecorate %settings 0 Offset 0
OpMemberDecorate %settings 1 Offset 4
OpMemberDecorate %settings 2 Offset 32
OpDecorate %buffer DescriptorSet 7
OpDecorate %buffer Binding 13
)");
    CheckSame(recipe, module, Assemble(wanted), "the fields of a cbuffer", {}, 1, 1);
    // From 1.4 on the validator wants the variable in the entry point's list.
    CheckSame(recipe, Assemble(plain, SPV_ENV_UNIVERSAL_1_4), Assemble(wanted), "a cbuffer in SPIR-V 1.4", {}, 1, 1);
    const auto parsed = Recipe::ParseFromText(recipe);
    const auto declared = parsed->GetDeclaredResources();
    Check(declared.size() == 1 && declared[0].handle == "settings" && declared[0].binding_class == dxp::BindingClass::CBuffer && declared[0].register_index == 13U && !declared[0].space && !declared[0].conditional && declared[0].type.cbuffer && declared[0].type.cbuffer->fields.size() == 3,
          "what a recipe adds is known without a module");
    PatchOptions options;
    options.SetEnv("luma_set", 5);
    const auto report = parsed->Execute(module, options);
    if (!report) return Check(false, report.error());
    const auto& binding = report->new_bindings.at("settings");
    Check(binding.register_index == 13U && binding.space == 5U && binding.type.cbuffer && binding.type.cbuffer->size_in_bytes == 48 && binding.binding_class == dxp::BindingClass::CBuffer, "the report says where it was added");
    const auto program = ShaderProgram::FromBytes(report->output_bytes);
    const uint32_t variable = Named(*program, "settings");
    Check(variable != 0 && program->FindDecoration(variable, SpvDecorationDescriptorSet) == 5U && program->FindDecoration(variable, SpvDecorationBinding) == 13U && Named(*program, "Settings") != 0, "the handle and the type are names in the module");
  }
  {
    const std::string globals = R"(%image = OpTypeImage %float 3D 0 0 0 1 Unknown
%image_pointer = OpTypePointer UniformConstant %image
%sampler = OpTypeSampler
%sampler_pointer = OpTypePointer UniformConstant %sampler
%sampled = OpTypeSampledImage %image
%lut = OpVariable %image_pointer UniformConstant
%linear = OpVariable %sampler_pointer UniformConstant
%three = OpConstantComposite %vec3 %f2 %f2 %f2
)";
    const std::string decorations = "OpDecorate %lut DescriptorSet 7\nOpDecorate %lut Binding 45\nOpDecorate %linear DescriptorSet 7\nOpDecorate %linear Binding 33\n";
    const std::string sample = "%rgb = OpVectorShuffle %vec3 %color %color 0 1 2\n%l = OpLoad %image %lut\n%s = OpLoad %sampler %linear\n%both = OpSampledImage %sampled %l %s\n";
    CheckSame(Additions(kLut, kSum + "      emit: [{op: ImageSampleExplicitLod, operands: [{resource: lut}, {resource: linear_clamp}, {capture: sum, components: xyz}, {constant: 0.5}], replace_captured: sum}]\n"), module,
              Assemble(Added(sample + "%texel = OpImageSampleExplicitLod %vec4 %both %rgb Lod %half\nOpStore %out %texel\n", globals, decorations)), "a sample with a level", {}, 1, 1);
    CheckSame(Additions(kLut, kSum + "      emit: [{op: ImageSampleImplicitLod, operands: [{resource: lut}, {resource: linear_clamp}, {constant: 2}], components: w, replace_captured: sum}]\n"), module,
              Assemble(Added(sample + "%texel = OpImageSampleImplicitLod %vec4 %both %three\n%w = OpCompositeExtract %float %texel 3\n%all = OpCompositeConstruct %vec4 %w %w %w %w\nOpStore %out %all\n", globals, decorations)),
              "a sample at a constant place, one component", {}, 1, 1);
  }
  {
    // The pixel's position, for a texture that is read without a sampler.
    const std::string noise = R"(    textures: [{handle: noise, set: luma_set, binding: 40, kind: Texture2DArray, element_type: U32}]
    inputs: [{handle: position, built_in: FragCoord}, {handle: position_again, built_in: FragCoord}, {handle: front, built_in: FrontFacing}]
)";
    const std::string fetch = Additions(noise, kSum + R"(      emit:
        - {name: pixel, op: ConvertFToS, type: I32, operands: [{resource: position, components: xy}]}
        - {name: layer, op: ConvertFToS, type: I32, operands: [{resource: position_again, components: z}]}
        - {name: texel, op: ImageFetch, operands: [{resource: noise}, {op: CompositeConstruct, operands: [{capture: pixel}, {capture: layer}]}, {constant: 0}]}
        - {name: number, op: ConvertUToF, type: F32, operands: [{capture: texel}]}
        - {op: Select, operands: [{resource: front}, {capture: number}, {capture: sum}], replace_captured: sum}
)");
    const std::string read = R"(%xyzw = OpLoad %vec4 %position
%xyz = OpVectorShuffle %vec3 %xyzw %xyzw 0 1 2
%at = OpConvertFToS %int3 %xyz
%i = OpLoad %image %noise
%texel = OpImageFetch %uint4 %i %at Lod %n0
%number = OpConvertUToF %vec4 %texel
%facing = OpLoad %bool %front
%faces = OpCompositeConstruct %bool4 %facing %facing %facing %facing
%all = OpSelect %vec4 %faces %number %color
OpStore %out %all
)";
    const std::string globals = R"(%uint = OpTypeInt 32 0
%uint4 = OpTypeVector %uint 4
%int3 = OpTypeVector %int 3
%bool4 = OpTypeVector %bool 4
%in_bool = OpTypePointer Input %bool
%image = OpTypeImage %uint 2D 0 1 0 1 Unknown
%image_pointer = OpTypePointer UniformConstant %image
%noise = OpVariable %image_pointer UniformConstant
%position = OpVariable %in_pointer Input
%front = OpVariable %in_bool Input
)";
    const std::string decorations = "OpDecorate %noise DescriptorSet 7\nOpDecorate %noise Binding 40\nOpDecorate %position BuiltIn FragCoord\nOpDecorate %front BuiltIn FrontFacing\n";
    const Bytes wanted = Assemble(Added(read, globals, decorations, " %position %front"));
    CheckSame(fetch, module, wanted, "a texel at the pixel's position", {}, 1, 1);
    // The validator rejects a second input with the same built-in.
    const std::string has_position = Added("%unused = OpLoad %vec4 %position\nOpStore %out %color\nOpStore %out1 %unused\n", "%position = OpVariable %in_pointer Input\n", "OpDecorate %position BuiltIn FragCoord\n", " %position");
    CheckSame(fetch, Assemble(has_position), Assemble(Added(read + "OpStore %out1 %xyzw\n", globals, decorations, " %position %front")), "an input the shader has", {}, 1, 1);
  }
  {
    const std::string functions = R"(  - kind: declare_function
    name: half_of
    params: [value]
    emit: [{name: scaled, op: FMul, operands: [{capture: value}, {constant: 0.5}]}]
    return: {capture: scaled}
  - kind: declare_function
    name: mix
    params: [a, b, factor]
    emit:
      - {name: rest, op: FSub, operands: [{constant: 1}, {capture: factor}]}
      - {name: first, op: FMul, operands: [{capture: a}, {capture: rest}]}
    return: {op: FAdd, operands: [{capture: first}, {op: FMul, operands: [{function: half_of, operands: [{capture: b}]}, {capture: factor}]}]}
)";
    // Its result can be used as any value, and a name inside of it doesn't hide one of the rule.
    const std::string rule = kSum + R"(      emit:
        - {name: first, op: FMul, operands: [{capture: sum}, {capture: sum}]}
        - {name: mixed, function: mix, operands: [{capture: sum}, {capture: first}, {op: GLSL.FAbs, operands: [{capture: sum, components: x}]}]}
        - {op: FAdd, operands: [{capture: mixed}, {function: mix, operands: [{constant: [1, 2, 3, 4]}, {capture: first}, {constant: 0.25, type: F32}]}], replace_captured: sum}
)";
    CheckSame(Additions(kSettings, rule, functions), module, Assemble(Module(Color(R"(%first = OpFMul %vec4 %color %color
%x = OpCompositeExtract %float %color 0
%factor = OpExtInst %float %glsl FAbs %x
%rest = OpFSub %float %f1 %factor
%a = OpVectorTimesScalar %vec4 %color %rest
%b = OpVectorTimesScalar %vec4 %first %half
%c = OpVectorTimesScalar %vec4 %b %factor
%mixed = OpFAdd %vec4 %a %c
%d = OpVectorTimesScalar %vec4 %first %eighth
%sum = OpFAdd %vec4 %d %numbers
%all = OpFAdd %vec4 %mixed %sum
OpStore %out %all
)"),
                                                                             "%eighth = OpConstant %float 0.125\n%f3 = OpConstant %float 3\n%a1 = OpConstant %float 0.75\n%a2 = OpConstant %float 1.5\n%a3 = OpConstant %float 2.25\n%numbers = OpConstantComposite %vec4 %a1 %a2 %a3 %f3\n")),
              "functions", {}, 1, 3);
  }
  {
    const auto material = [&](const char* name) { return Assemble(ReadText(folder / name), SPV_ENV_UNIVERSAL_1_3); };
    const std::string recipe = ReadText(folder.parent_path().parent_path() / "recipes" / "spirv_material_hdr.recipe.yml");
    CheckSame(recipe, material("material.spvasm"), material("material_hdr.spvasm"), "a material in HDR", {}, 1, 2);
    const auto report = Run(recipe, material("material.spvasm"));
    Check(report && report->steps.size() == 5 && Matches(*report, 3) == 1 && Matches(*report, 4) == 1, "all rules of the material match");
  }
  {
    // A step that can't add something.
    const std::string taken = Added("OpStore %out %color\n", R"(%image = OpTypeImage %float 3D 0 0 0 1 Unknown
%image_pointer = OpTypePointer UniformConstant %image
%old = OpVariable %image_pointer UniformConstant
)",
                                    "OpDecorate %old DescriptorSet 7\nOpDecorate %old Binding 45\n");
    const std::string rule = kSum + "      emit: [{op: ImageSampleImplicitLod, operands: [{resource: lut}, {resource: linear_clamp}, {capture: sum, components: xyz}], replace_captured: sum}]\n";
    Check(Run(Additions(kLut, rule), Assemble(taken)).has_value(), "two variables for the same texture");
    const std::string sampler = Additions("    samplers: [{handle: s, set: 7, binding: 45}]\n", kSum);
    CheckError(sampler, Assemble(taken), "'s': set 7 binding 45 is another kind of resource already");
    CheckError(Additions("    samplers: [{handle: s, set: 7, binding: 45}]\n    textures: [{handle: t, set: 7, binding: 45}]\n", kSum), module, "set 7 binding 45 is another kind");
    const std::string optional = Replaced(sampler, "    name: add\n", "    name: add\n    required: false\n");
    const auto skipped = Run(optional, Assemble(taken));
    Check(skipped && !skipped->modified && skipped->new_bindings.empty(), "a step that isn't required skips what it can't add");
    CheckError(Additions("    inputs: [{handle: i, built_in: VertexIndex}]\n", kSum), module, "isn't an input of this shader stage");
    std::string never = Replaced(Additions(kLut, rule), "    name: add\n", "    name: add\n    condition: {is: luma_set, not: true}\n");
    CheckError(never, module, "'lut' wasn't added");
    CheckError(Replaced(Additions(kLut, rule), "luma_set: 7", "luma_set: -1"), module, "'luma_set' isn't a set or a binding");
    CheckError(Replaced(Additions(kLut, rule), "luma_set: 7", "luma_set: 1.5"), module, "'luma_set' isn't a set or a binding");
    CheckError(Replaced(Additions(kLut, rule), "luma_set: 7", "other: 7"), module, "'luma_set' isn't set");
  }
  const auto adds = [&](const std::string& added, std::string_view message) { CheckError(Additions(added, kSum), module, message); };
  {
    // Integers have no filter, and only a pixel shader has a level of its own.
    const std::string sample = kSum + "      emit: [{op: ImageSampleImplicitLod, operands: [{resource: lut}, {resource: linear_clamp}, {capture: sum, components: xyz}], replace_captured: sum}]\n";
    CheckError(Additions(Replaced(kLut, "kind: Texture3D", "kind: Texture3D, element_type: U32"), sample), module, "a texture of integers can't be sampled");
    const Bytes vertex = Assemble(Replaced(Replaced(plain, "OpEntryPoint Fragment", "OpEntryPoint Vertex"), "OpExecutionMode %main OriginUpperLeft\n", ""));
    CheckError(Additions(kLut, sample), vertex, "only a pixel shader has an implicit level of detail");
    const auto indexed = Run(Additions("    inputs: [{handle: vertex, built_in: VertexIndex}]\n", kSum + "      emit: [{op: FMul, operands: [{capture: sum}, {op: ConvertSToF, type: F32, operands: [{resource: vertex}]}], replace_captured: sum}]\n"), vertex);
    Check(indexed && indexed->modified, "an input of a vertex shader");
    if (indexed) CheckValid(indexed->output_bytes, "an input of a vertex shader");
  }
  adds("", "it adds nothing");
  adds("    textures: [{binding: 1}]\n", "needs a handle");
  adds("    textures: [{handle: t}]\n", "'t' needs a binding");
  adds("    textures: [{handle: t, binding: 1}]\n    samplers: [{handle: t, binding: 2}]\n", "the handle 't' is taken");
  adds("    textures: [{handle: t, binding: 1, element_type: F16}]\n", "element_type must be F32, U32 or I32");
  adds("    cbuffers: [{handle: c, binding: 1, size: 16}]\n", "needs fields");
  adds("    inputs: [{handle: i, built_in: Layer}]\n", "'Layer' can't be added");
  const auto emits = [&](const std::string& emit, std::string_view message) {
    CheckError(Additions(kSettings + kLut + "    inputs: [{handle: position, built_in: FragCoord}]\n", kSum + "      emit: [{" + emit + ", replace_captured: sum}]\n"), module, message);
  };
  emits("resource: other", "the resource 'other' isn't added before");
  emits("resource: settings, field: other", "'settings' has no field 'other'");
  emits("resource: lut, field: gain", "'lut' isn't a cbuffer");
  emits("resource: settings", "'settings' has no");
  emits("resource: lut", "'lut' has no value of its own");
  emits("capture: sum, field: gain", "a field needs the resource");
  emits("capture: sum, components: rgb", "components are 1 to 4 of xyzw");
  emits("constant: 1, type: F32, components: x", "a constant has no components");
  emits("resource: position, type: F32", "only an op or a constant can have a type");
  emits("function: other", "the function 'other' isn't declared before");
  emits("op: FAdd, operands: [{resource: settings, field: gain, components: y}, {constant: 1}]", "a value of 1 components has no 'y'");
  emits("op: ImageSampleImplicitLod, operands: [{capture: sum}, {resource: linear_clamp}, {capture: sum}]", "operand 0 isn't a resource");
  emits("op: ImageSampleImplicitLod, operands: [{resource: linear_clamp}, {resource: linear_clamp}, {capture: sum}]", "'linear_clamp' isn't a texture");
  emits("op: ImageSampleImplicitLod, operands: [{resource: lut}, {resource: lut}, {capture: sum, components: xyz}]", "'lut' isn't a sampler");
  emits("op: ImageSampleImplicitLod, operands: [{resource: lut}, {resource: linear_clamp}, {capture: sum}]", "operand 2 has 4 components, not 3");
  emits("op: ImageFetch, operands: [{resource: lut}, {capture: sum, components: xyz}, {constant: 0}]", "operand 1 has the wrong type");
  emits("op: CompositeConstruct, operands: [{capture: sum}, {constant: 1}]", "more than 4 components");
  emits("op: CompositeConstruct, operands: [{constant: 1}, {constant: 1}]", "all of its operands are constants");
  emits("op: CompositeConstruct, operands: [{capture: sum}]", "2 to 4 operands");
  emits("op: CompositeConstruct, operands: [{capture: sum, components: x}, {resource: settings, field: mode}]", "different types");
  const auto declares = [&](const std::string& function, std::string_view message, const std::string& emit = "{function: f, operands: [{capture: sum}], replace_captured: sum}") {
    CheckError(Additions(kSettings, kSum + "      emit: [" + emit + "]\n", "  - kind: declare_function\n    name: f\n" + function), module, message);
  };
  declares("    params: [a, a]\n    return: {capture: a}\n", "the parameter 'a' has no name or a taken one");
  declares("    params: [a]\n    return: {capture: sum}\n", "return: 'sum' isn't captured or emitted before");
  declares("    params: [a]\n    emit: [{capture: a}]\n    return: {capture: a}\n", "the emit '' has no name");
  declares("    params: [a]\n    emit: [{name: b, capture: a, replace_captured: a}]\n    return: {capture: a}\n", "a function can't replace anything");
  declares("    params: [a]\n    return: {function: f, operands: [{capture: a}]}\n", "the function 'f' isn't declared before");
  declares("    params: [a]\n    return: {resource: settings, field: other}\n", "'settings' has no field 'other'");
  declares("    params: [a, b]\n    return: {capture: a}\n", "'f' has 2 parameters, not 1");
  declares("    params: [a]\n    return: {op: IAdd, operands: [{capture: a}, {constant: 1}]}\n", "in 'f': can't emit 'IAdd'");
}

// What a rule finds in textures and buffers, and what it tells the host.
void CheckReads() {
  const std::string text = Replaced(Module(Color(R"(%l = OpLoad %image %texture
%s = OpLoad %sampler %linear
%both = OpSampledImage %sampled %l %s
%uv = OpVectorShuffle %vec2 %input %input 0 1
%a = OpImageSampleImplicitLod %vec4 %both %uv
%all = OpLoad %combined %texture2
%b = OpImageSampleImplicitLod %vec4 %all %uv
%row_pointer = OpAccessChain %u_vec4 %buffer %n1 %n2
%row = OpLoad %vec4 %row_pointer
%x_pointer = OpAccessChain %u_float %buffer %n2 %n1 %n3
%x = OpLoad %float %x_pointer
%c = OpFMul %vec4 %a %row
%d = OpVectorTimesScalar %vec4 %b %x
%sum = OpFAdd %vec4 %c %d
%more = OpFAdd %vec4 %sum %one4
OpStore %out %more
%squared = OpFAdd %float %x %half
%all4 = OpCompositeConstruct %vec4 %squared %squared %squared %squared
OpStore %out1 %all4
)"),
                                           R"(%image = OpTypeImage %float 2D 0 0 0 1 Unknown
%image_pointer = OpTypePointer UniformConstant %image
%sampler = OpTypeSampler
%sampler_pointer = OpTypePointer UniformConstant %sampler
%sampled = OpTypeSampledImage %image
%image2 = OpTypeImage %float 2D 2 0 0 1 Unknown
%combined = OpTypeSampledImage %image2
%combined_pointer = OpTypePointer UniformConstant %combined
%three = OpConstant %int 3
%rows = OpTypeArray %vec4 %three
%matrix = OpTypeMatrix %vec4 4
%block = OpTypeStruct %float %rows %matrix
%block_pointer = OpTypePointer Uniform %block
%u_vec4 = OpTypePointer Uniform %vec4
%u_float = OpTypePointer Uniform %float
%texture = OpVariable %image_pointer UniformConstant
%texture2 = OpVariable %combined_pointer UniformConstant
%linear = OpVariable %sampler_pointer UniformConstant
%buffer = OpVariable %block_pointer Uniform
)"),
                                    "%void =", R"(OpDecorate %block Block
OpDecorate %rows ArrayStride 16
OpMemberDecorate %block 0 Offset 0
OpMemberDecorate %block 1 Offset 16
OpMemberDecorate %block 2 Offset 64
OpMemberDecorate %block 2 ColMajor
OpMemberDecorate %block 2 MatrixStride 16
OpDecorate %texture DescriptorSet 1
OpDecorate %texture Binding 3
OpDecorate %texture2 DescriptorSet 0
OpDecorate %texture2 Binding 5
OpDecorate %linear DescriptorSet 1
OpDecorate %linear Binding 4
OpDecorate %buffer DescriptorSet 2
OpDecorate %buffer Binding 6
%void =)");
  const Bytes module = Assemble(text);
  CheckValid(module, "a module with resources");
  const auto find = [&](const std::string& match, uint32_t matches, const std::string& what) { return Apply(Rule("      match: " + match + "\n"), module, what, matches); };
  find("{op: ImageSampleImplicitLod, operands: [{resource: {set: 1, binding: 3}}]}", 1, "a texture");
  find("{op: ImageSampleImplicitLod, operands: [{resource: {set: 0, binding: 5}}]}", 1, "a combined texture");
  find("{op: ImageSampleImplicitLod, operands: [{resource: {set: 0, binding: 3}}]}", 0, "a texture of another set");
  find("{op: ImageSampleImplicitLod, operands: [{resource: {set: 1, binding: 4}}]}", 0, "the sampler isn't the texture");
  find("{op: FMul, operands: [{resource: {set: 2, binding: 6}}]}", 2, "values of a buffer");
  find("{op: FMul, operands: [{resource: {set: 2, binding: 6, offset: [48, 52, 56, 60]}}]}", 1, "a row of an array");
  find("{op: FMul, operands: [{resource: {set: 2, binding: 6, offset: [48, 52, 56, 64]}}]}", 0, "another row");
  find("{op: FMul, operands: [{resource: {set: 2, binding: 6, offset: 92}}]}", 1, "a number of a matrix");
  find("{op: FMul, operands: [{resource: {set: 2, binding: 6, offset: [92, 92, 92]}}]}", 0, "offsets for another number of components");
  {
    // The numbers of a row major matrix: the column is 4 bytes further, the row 16.
    const Bytes rows = Assemble(Replaced(text, "ColMajor", "RowMajor"));
    CheckValid(rows, "a row major matrix");
    Apply(Rule("      match: {op: FMul, operands: [{resource: {set: 2, binding: 6, offset: 116}}]}\n"), rows, "a number of a row major matrix");
  }
  find("{op: FAdd, operands: [{resource: {set: 2, binding: 6, offset: 92}}]}", 1, "one number of a matrix");
  find("{op: FAdd, operands: [{resource: {set: 2, binding: 6, offset: [92, 92]}}]}", 0, "more offsets than components");
  const RecipeReport textures = find("{op: ImageSampleImplicitLod, capture: texel, operands: [{resource: {set: 1, binding: 3}, capture: texture}]}", 1, "a captured texture");
  const auto exported = textures.resource_usage.find("texture");
  Check(exported != textures.resource_usage.end() && exported->second.binding_class == dxp::BindingClass::Texture && exported->second.register_index == 3U && exported->second.space == 1U && !textures.resource_usage.contains("texel"), "where a captured texture is");
  const RecipeReport rows = find("{op: FMul, capture: product, operands: [{resource: {set: 2, binding: 6, offset: 92}, capture: factor}]}", 1, "a captured value of a buffer");
  Check(rows.resource_usage.contains("factor") && rows.resource_usage.at("factor").binding_class == dxp::BindingClass::CBuffer && rows.resource_usage.at("factor").space == 2U && !rows.resource_usage.contains("product"), "where a captured value of a buffer is");
  const RecipeReport constants = find("{op: FAdd, operands: [{op: FAdd}, {op: constant, capture: offset}]}", 1, "a captured constant");
  const auto immediate = constants.immediate_values.find("offset");
  Check(immediate != constants.immediate_values.end() && immediate->second.type == dxp::ComponentType::F32 && immediate->second.raw_values == std::vector<uint64_t>(4, 0x3F800000U), "what a captured constant is");
  const auto error = [&](const std::string& operand, std::string_view message) { CheckError(Rule("      match: {op: FMul, operands: [" + operand + "]}\n"), module, message); };
  error("{resource: {set: 2, binding: 6}, constant: 1}", "a pattern with a resource has no op");
  error("{resource: {set: 2, binding: 6}, op: FMul}", "a pattern with a resource has no op");
  error("{resource: {set: 2, binding: 6, offset: missing}}", "'missing' isn't set");
  error("{resource: {set: 2, binding: 6, offset: [1, 2, 3, 4, 5]}}", "1 to 4 components");
}

// ── Calls ───────────────────────────────────────────────────────────────────

void CheckCalls(const std::filesystem::path& folder) {
  const auto module = [&](const std::string& name) { return Assemble(ReadText(folder / (name + ".spvasm")), SPV_ENV_UNIVERSAL_1_3); };
  // Case 4 has the clamp for the three components of the calls, in one of its two returns.
  for (const auto& [name, matches] : {std::pair("calls_1", 3U), std::pair("calls_2", 1U), std::pair("calls_3", 1U), std::pair("calls_4", 3U)}) {
    CheckSame(kUnclamp, module(name), module(std::string(name) + "_expected"), name, {}, matches);
    // From 1.4 on an entry point lists the variables that take a value past a call.
    Apply(kUnclamp, Assemble(ReadText(folder / (std::string(name) + ".spvasm")), SPV_ENV_UNIVERSAL_1_4), std::string(name) + " in SPIR-V 1.4", matches);
  }
  Apply(kUnclamp, module("calls_6"), "a function that writes to its parameter", 0);
  {
    const Bytes dxvk = module("dxvk2_1");
    const RecipeReport report = Apply(kUnclamp, dxvk, "DXVK 2");
    if (!report.output_bytes.empty()) CheckPixels(dxvk, report.output_bytes, "DXVK 2", UnclampedRgb);
  }
  {
    const RecipeReport report = Apply(kUnclamp, module("calls_1"), "a helper", 3);
    const auto program = ShaderProgram::FromBytes(report.output_bytes);
    Check(std::ranges::none_of(program->Instructions(), [](const auto& it) { return it.opcode == SpvOpVariable && it.operands[0] == SpvStorageClassPrivate; }), "what a helper returns is replaced where it is called");
  }
  {
    // Parameters that are values, not pointers, and functions that are called once.
    const std::string functions = R"(%scale_type = OpTypeFunction %vec4 %vec4 %float %float
%pick_type = OpTypeFunction %vec4 %vec4 %bool
%write_type = OpTypeFunction %void %float %vec4
%same_type = OpTypeFunction %float %float
%scale = OpFunction %vec4 None %scale_type
%scale_x = OpFunctionParameter %vec4
%scale_a = OpFunctionParameter %float
%scale_b = OpFunctionParameter %float
%scale_entry = OpLabel
%scaled = OpVectorTimesScalar %vec4 %scale_x %scale_b
%scale_sum = OpCompositeConstruct %vec4 %scale_a %scale_a %scale_a %scale_a
%scale_result = OpFAdd %vec4 %scaled %scale_sum
OpReturnValue %scale_result
OpFunctionEnd
%pick = OpFunction %vec4 None %pick_type
%pick_x = OpFunctionParameter %vec4
%pick_first = OpFunctionParameter %bool
%pick_entry = OpLabel
OpSelectionMerge %pick_end None
OpBranchConditional %pick_first %pick_then %pick_end
%pick_then = OpLabel
%pick_abs = OpExtInst %vec4 %glsl FAbs %pick_x
OpReturnValue %pick_abs
%pick_end = OpLabel
%pick_square = OpFMul %vec4 %pick_x %pick_x
OpReturnValue %pick_square
OpFunctionEnd
%same = OpFunction %float None %same_type
%same_x = OpFunctionParameter %float
%same_entry = OpLabel
OpReturnValue %same_x
OpFunctionEnd
%minus_one = OpFunction %float None %same_type
%minus_one_x = OpFunctionParameter %float
%minus_one_entry = OpLabel
%minus_one_result = OpFSub %float %minus_one_x %f1
OpReturnValue %minus_one_result
OpFunctionEnd
%write = OpFunction %void None %write_type
%write_alpha = OpFunctionParameter %float
%write_x = OpFunctionParameter %vec4
%write_entry = OpLabel
%write_variable = OpVariable %local Function
OpStore %write_variable %write_x
%write_loaded = OpLoad %vec4 %write_variable
%write_all = OpCompositeInsert %vec4 %write_alpha %write_loaded 3
OpStore %out %write_all
OpReturn
OpFunctionEnd
)";
    const auto calls = [&](const std::string& body) { return Assemble(Module(Color("%x = OpCompositeExtract %float %input 0\n%big = OpFOrdGreaterThan %bool %x %half\n%tone = OpExtInst %vec4 %glsl FAbs %color\n" + body), "", "%vec4", functions)); };
    const std::string write = "%done = OpFunctionCall %void %write %x %last\n";
    const Bytes clamped = calls("%last = OpExtInst %vec4 %glsl FClamp %tone %zero4 %one4\n" + write);
    CheckSame(kUnclamp, clamped, calls("%last = OpCopyObject %vec4 %tone\n" + write), "a parameter that is a value");
    const std::string scale = "%y = OpFAdd %float %x %x\n%last = OpFunctionCall %vec4 %scale %tone %x %y\n" + write;
    // The product is in the function, and what it gets is calculated outside.
    CheckSame(Rule("      match: {op: FMul, capture: product, operands: [{op: GLSL.FAbs, capture: a}, {op: FAdd, capture: b}]}\n      emit: [{op: FSub, operands: [{capture: a}, {capture: b}], replace_captured: product}]\n"), calls(scale),
              calls("%y = OpFAdd %float %x %x\n%ys = OpCompositeConstruct %vec4 %y %y %y %y\n%xs = OpCompositeConstruct %vec4 %x %x %x %x\n%difference = OpFSub %vec4 %tone %ys\n%last = OpFAdd %vec4 %difference %xs\n" + write), "what a function gets, used in it");
    const auto find = [&](const std::string& match, const std::string& body, uint32_t matches, const std::string& what) { Apply(Rule("      match: " + match + "\n"), calls(body), what, matches); };
    const std::string pick = "%picked = OpFunctionCall %vec4 %pick %color %big\n%last = OpFSub %vec4 %picked %one4\n" + write;
    find("{op: FSub, operands: [{op: GLSL.FAbs}]}", pick, 0, "one of two values that a function returns");
    find("{op: FSub, operands: [{op: FMul}]}", pick, 0, "the other value that a function returns");
    const std::string same = "%one = OpFunctionCall %float %same %f1\n%again = OpFunctionCall %float %same %x\n%two = OpFAdd %float %one %f1\n%three = OpFSub %float %again %x\n%four = OpFMul %float %two %three\n%last = OpCompositeConstruct %vec4 %four %four %four %four\n" + write;
    find("{op: FAdd, operands: [{op: constant, capture: one}, {match_capture: one}]}", same, 1, "a constant that goes through a call");
    find("{op: FSub, operands: [{op: constant, capture: one}, {match_capture: one}]}", "%zero = OpFunctionCall %float %minus_one %f1\n%last = OpCompositeConstruct %vec4 %zero %zero %zero %zero\n" + write, 1, "a constant that a function gets and has");
    find("{op: FSub, operands: [{capture: x}, {match_capture: x}]}", same, 1, "a value that goes through a call");
    find("{op: FSub, operands: [{constant: 1}]}", same, 0, "what another call gets");
  }
  const Bytes textures = module("calls_5");
  CheckSame(Rule("      match: {op: ImageSampleImplicitLod, capture: light, operands: [{resource: {set: 0, binding: 14}}]}\n      emit: [{op: GLSL.NMax, operands: [{capture: light}, {constant: 0}], replace_captured: light}]\n"), textures, module("calls_5_expected"), "a texture that a function gets");

  // The second output is Gamma(x), Gamma(y), Saturate(Gamma(z)) and Saturate(w).
  const auto change = [&](const std::string& rule, const std::string& what, const auto& pixel) {
    const RecipeReport report = Apply(Rule(rule), textures, what);
    if (report.output_bytes.empty()) return;
    CheckPixels(textures, report.output_bytes, what, [&](std::vector<double> old, const std::vector<double>& unclamped) {
      pixel(std::span(old).subspan(4), std::span(unclamped).subspan(4));
      return old;
    });
  };
  const std::string clamped_power = "      match: {op: saturate, capture: clamped, operands: [{op: GLSL.Pow, capture: power, operands: [{op: GLSL.FAbs, capture: positive, operands: [{capture: x}]}]}]}\n";
  change(clamped_power + "      emit: [{capture: power, replace_captured: clamped}]\n", "a clamp of one of the calls", [](auto old, auto unclamped) { old[2] = unclamped[2]; });
  change(clamped_power + "      emit: [{op: FMul, operands: [{capture: power}, {constant: 2}], replace_captured: power}]\n", "what one of the calls returns", [](auto old, auto unclamped) { old[2] = std::min(unclamped[2] * 2.0, 1.0); });
  change(clamped_power + "      emit: [{op: GLSL.FAbs, operands: [{capture: x}], replace_captured: clamped}]\n", "what one of the calls gets", [](auto old, auto unclamped) { old[2] = std::pow(unclamped[2], 1.0 / 2.2); });
  change("      match: {op: GLSL.Pow, capture: power, operands: [{op: GLSL.FAbs, capture: positive}]}\n      emit: [{op: FMul, operands: [{capture: power}, {constant: 2}], replace_captured: power}]\n", "a function, for all of its calls", [](auto old, auto unclamped) {
    old[0] *= 2.0;
    old[1] *= 2.0;
    old[2] = std::min(unclamped[2] * 2.0, 1.0);
  });
  CheckError(Rule(clamped_power + "      emit: [{constant: 1, type: F32, replace_captured: positive}]\n"), textures, "can't replace 'positive': it is calculated in a function that has other calls too");
  CheckError(Rule(clamped_power + "      emit: [{capture: positive, replace_captured: clamped}]\n"), textures, "'positive' isn't calculated on every way");
}

// ── Errors ──────────────────────────────────────────────────────────────────

void CheckErrors() {
  const Bytes module = Assemble(kWhole);
  const auto error = [&](const std::string& rule, std::string_view message) { CheckError(Rule(rule), module, message); };
  error("      match: {op: Clamp}\n", "unknown op 'Clamp'");
  error("      match: {op: CompositeExtract}\n", "values are followed through it");
  error("      match: {capture: x}\n", "match needs an op");
  error("      match: {op: constant}\n", "can't match just a constant");
  error("      match: {op: Store, capture: x}\n", "'Store' has no value");
  error("      match: {op: FAdd, operands: [{}, {}, {}]}\n", "'FAdd' has 2 operands");
  error("      match: {op: FAdd, operands: [{operands: [{}]}]}\n", "needs an op");
  error("      match: {op: FAdd, operands: [{op: FMul, constant: 1}]}\n", "either a constant or the op");
  error("      match: {op: FAdd, operands: [{constant: [1, 2, 3, 4, 5]}]}\n", "1 to 4 components");
  error("      match: {op: FAdd, operands: [{capture: x}, {capture: x}]}\n", "'x' is captured twice");
  error("      match: {op: FAdd, operands: [{match_capture: x}, {capture: x}]}\n", "match_capture 'x' isn't captured before");
  error("      match: {op: FAdd, operands: [{constant: missing}]}\n", "'missing' isn't set");
  error("      match: {op: saturate, feeds: {components: rgb}}\n", "components are some of xyzw");
  error("      match: {op: saturate, color: x}\n", "parse: ");
  const std::string match = "      match: {op: saturate, capture: clamped, operands: [{capture: color}]}\n      emit: ";
  error(match + "[{capture: color}]\n", "emit replaces nothing");
  error(match + "[{capture: other, replace_captured: clamped}]\n", "'other' isn't captured or emitted before");
  error(match + "[{capture: color, replace_captured: other}]\n", "replace_captured 'other'");
  error(match + "[{capture: color, op: FNegate, replace_captured: clamped}]\n", "one of op, function, capture, constant and resource");
  error(match + "[{op: ImageGather, replace_captured: clamped}]\n", "can't be emitted");
  error(match + "[{op: FAdd, operands: [{capture: color}], replace_captured: clamped}]\n", "'FAdd' has 2 operands, not 1");
  error(match + "[{op: ConvertFToU, operands: [{capture: color}], replace_captured: clamped}]\n", "needs a type");
  error(match + "[{op: FNegate, type: F32, operands: [{capture: color}], replace_captured: clamped}]\n", "has the type of its operands");
  error(match + "[{constant: 1, replace_captured: clamped}]\n", "needs a type");
  error(match + "[{name: color, capture: color, replace_captured: clamped}]\n", "'color' of an emit is taken");
  error(match + "[{op: FAdd, operands: [{constant: 1}, {constant: 1}], replace_captured: clamped}]\n", "all of its operands are constants");
  error(match + "[{op: IAdd, operands: [{capture: color}, {constant: 1}], replace_captured: clamped}]\n", "wrong type");
  error(match + "[{op: IsNan, operands: [{capture: color}], replace_captured: clamped}]\n", "another type");
  error(match + "[{op: FAdd, operands: [{capture: color}, {constant: [1, 2]}], replace_captured: clamped}]\n", "2 and 4 components");
  error(match + "[{constant: [1, 2], type: F32, replace_captured: clamped}]\n", "it has 4 components, the new value 2");
  error(match + "[{op: ConvertUToF, type: F16, operands: [{op: ConvertFToU, type: U32, operands: [{capture: color}]}], replace_captured: clamped}]\n", "doesn't have the type");
  error(match + "[{op: ConvertFToU, type: F32, operands: [{capture: color}], replace_captured: clamped}]\n", "its type doesn't fit");
  error(match + "[{op: Select, operands: [{op: IsNan, operands: [{capture: color}]}, {capture: color}, {op: ConvertFToU, type: U32, operands: [{capture: color}]}], replace_captured: clamped}]\n", "different types");
  error(match + "[{op: Dot, operands: [{op: Dot, operands: [{capture: color}, {constant: 1}]}, {constant: 1}], replace_captured: clamped}]\n", "one component, not a vector's");
  error(match + "[{op: Bitcast, type: F16, operands: [{capture: color}], replace_captured: clamped}]\n", "another size");
  error("      match: {op: saturate, operands: [{capture: color}], feeds: {output: 0}}\n      emit: [{capture: color, replace_captured: color}]\n", "with feeds only");
  CheckError(kUnclamp + kUnclamp.substr(kUnclamp.find("  - kind")), module, "is taken by another step");
  CheckError("version: 1\nsteps: [{kind: check_opcode_count, name: x, opcodes: [mov]}]\n", module, "unknown opcode 'mov'");
  CheckError("version: 1\nsteps: [{kind: check_shader_version, name: x, major: 1}]\n", module, "major and minor are required");
  CheckError(kUnclamp, {'D', 'X', 'B', 'C'}, "not a SPIR-V module");

  const Bytes doubles = Assemble(WithCapability(Module(Color(R"(%x = OpCompositeExtract %float %color 0
%exact = OpFConvert %double %x
%square = OpFMul %double %exact %exact
%back = OpFConvert %float %square
%all = OpCompositeConstruct %vec4 %back %back %back %back
OpStore %out %all
)"),
                                                       "%double = OpTypeFloat 64\n"),
                                                "Float64"));
  CheckError(Rule("      match: {op: FMul, capture: square}\n      emit: [{op: GLSL.Exp2, operands: [{capture: square}], replace_captured: square}]\n"), doubles, "64 bit numbers");

  // A part of a value can't be replaced for everything that uses it.
  const Bytes parts = Assemble(Module(Color(R"(%a = OpFMul %vec4 %color %color
%b = OpFMul %vec4 %input %input
%mixed = OpVectorShuffle %vec4 %a %b 0 1 6 7
%sum = OpFAdd %vec4 %mixed %one4
OpStore %out %sum
)")));
  CheckError(Rule("      match: {op: FAdd, operands: [{op: FMul, capture: product}, {constant: 1}]}\n      emit: [{constant: 1, type: F32, replace_captured: product}]\n"), parts, "made of parts of other values");
}

// ── Other modules ───────────────────────────────────────────────────────────

const std::string kGamma = Rule(R"(      match: {op: GLSL.Pow, capture: power, operands: [{capture: x}]}
      emit: [{op: GLSL.Exp2, operands: [{op: FMul, operands: [{op: GLSL.Log2, operands: [{capture: x}]}, {constant: 2.2}]}], replace_captured: power}]
)");
const std::string kScale = Rule(R"(      match: {op: FMul, capture: product}
      emit: [{op: mad, operands: [{capture: product}, {constant: 0.5}, {constant: 1}], replace_captured: product}]
)");

// Values and variables of the wrong type, which nothing may be read or written past.
void CheckTypes() {
  const Bytes narrow = Assemble(Module(Color(
      "%small = OpVectorShuffle %vec2 %color %color 0 1\n%zero2 = OpVectorShuffle %vec2 %zero4 %zero4 0 1\n%one2 = OpVectorShuffle %vec2 %one4 %one4 0 1\n"
      "%clamped = OpExtInst %vec2 %glsl FClamp %small %zero2 %one2\nOpStore %out %clamped\n")));
  Check(!IsValid(narrow), "two components stored to an output of four aren't valid");
  const auto report = Run(Replaced(kUnclamp, "components: xyz", "components: xy"), narrow);
  Check(report && !report->modified && Matches(*report) == 0, "a value of another type than the output isn't followed" + (report ? "" : ": " + report.error()));

  // The member that is where a pointer has its type is a fitting one.
  const Bytes built_in = Assemble(Replaced(Replaced(Module(Color("OpStore %out %color\n"), "%block = OpTypeStruct %float %vec4\n%coordinates = OpVariable %block Input\n"),
                                                    "%void =", "OpDecorate %coordinates BuiltIn FragCoord\n%void ="),
                                           "%out1\n", "%out1 %coordinates\n"));
  CheckError(Additions("    inputs: [{handle: position, built_in: FragCoord}]\n", kSum), built_in, "the shader has 'FragCoord' with an unknown type");
}

// Broken modules may be patched or not, but there is always an end, and an error has a message.
void CheckBroken(const std::string& text, const std::vector<std::string>& recipes) {
  const std::vector<uint32_t> words = ToWords(Assemble(text));
  std::vector<Recipe> parsed;
  for (const std::string& recipe : recipes) parsed.push_back(*Recipe::ParseFromText(recipe));
  for (size_t i = 0; i < words.size(); ++i) {
    for (const uint32_t value : {0U, 0xFFFFFFFFU, words[i] + 1, words[i] - 1, words[i] ^ 0x10000U, words[i] ^ 0x20U}) {
      std::vector<uint32_t> changed = words;
      changed[i] = value;
      for (const Recipe& recipe : parsed) {
        const auto report = recipe.Execute(ToBytes(changed));
        if (!report) Check(!report.error().empty(), "an error has a message");
      }
    }
  }
}

void CheckFolder(const std::filesystem::path& folder) {
  size_t modules = 0;
  std::vector<size_t> modified(3);
  size_t errors = 0;
  size_t skipped = 0;
  for (const auto& entry : std::filesystem::directory_iterator(folder)) {
    if (entry.path().extension() != ".spv") continue;
    const std::string text = ReadText(entry.path());
    const Bytes module(text.begin(), text.end());
    if (!IsValid(module)) {
      ++skipped;  // Some games ship modules the validator rejects, the result would be blamed for it.
      continue;
    }
    ++modules;
    size_t index = 0;
    for (const std::string* recipe : {&kUnclamp, &kGamma, &kScale}) {
      const auto report = Run(*recipe, module);
      const std::string what = entry.path().filename().string() + " with recipe " + std::to_string(index);
      if (!report) {
        ++errors;
        Check(false, what + ": " + report.error());
      } else if (report->modified) {
        ++modified[index];
        CheckValid(report->output_bytes, what);
      }
      ++index;
    }
  }
  std::cout << std::format("{} modules, changed by the output rule {}, by the pow rule {}, by the product rule {}, {} errors, {} skipped as invalid\n", modules, modified[0], modified[1], modified[2], errors, skipped);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "Usage: spirv_recipe_test <folder of the test modules> [folder of more modules]\n";
    return 1;
  }
  CheckCompilers(argv[1]);
  CheckFlows();
  CheckMatching();
  CheckEmission();
  CheckSteps();
  CheckResources(argv[1]);
  CheckAdditions(argv[1]);
  CheckReads();
  CheckCalls(argv[1]);
  CheckErrors();
  CheckTypes();
  const std::filesystem::path folder = argv[1];
  CheckBroken(kWhole, {kUnclamp, kScale});
  CheckBroken(ReadText(folder / "dxvk3_3.spvasm"), {kUnclamp, kScale});
  CheckBroken(ReadText(folder / "calls_4.spvasm"), {kUnclamp, kScale});
  CheckBroken(ReadText(folder / "material.spvasm"), {ReadText(folder.parent_path().parent_path() / "recipes" / "spirv_material_hdr.recipe.yml")});
  if (argc > 2) CheckFolder(argv[2]);
  if (failures == 0) std::cout << "spirv_recipe_test passed\n";
  return failures == 0 ? 0 : 1;
}
