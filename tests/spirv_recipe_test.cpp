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
#include <string>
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
  error(match + "[{capture: color, op: FNegate, replace_captured: clamped}]\n", "one of op, capture and constant");
  error(match + "[{op: ImageSampleImplicitLod, replace_captured: clamped}]\n", "can't be emitted");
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

// Broken modules may be patched or not, but there is always an end, and an error has a message.
void CheckBroken(const std::string& text) {
  const std::vector<uint32_t> words = ToWords(Assemble(text));
  const auto unclamp = Recipe::ParseFromText(kUnclamp);
  const auto scale = Recipe::ParseFromText(kScale);
  for (size_t i = 0; i < words.size(); ++i) {
    for (const uint32_t value : {0U, 0xFFFFFFFFU, words[i] + 1, words[i] - 1, words[i] ^ 0x10000U, words[i] ^ 0x20U}) {
      std::vector<uint32_t> changed = words;
      changed[i] = value;
      for (const auto* recipe : {&*unclamp, &*scale}) {
        const auto report = recipe->Execute(ToBytes(changed));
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
  CheckErrors();
  CheckBroken(kWhole);
  CheckBroken(ReadText(std::filesystem::path(argv[1]) / "dxvk3_3.spvasm"));
  if (argc > 2) CheckFolder(argv[2]);
  if (failures == 0) std::cout << "spirv_recipe_test passed\n";
  return failures == 0 ? 0 : 1;
}
