// The SPIR-V module editor: its instruction table against SPIRV-Headers' grammar, reading, writing and changing modules,
// and modules that are cut short or broken.

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#include <glaze/glaze.hpp>

#include "src/dxp/spirv/InstructionInfo.hpp"
#include "tests/helper/SpirvTestHelper.hpp"

// Not in the unnamed namespace, glaze needs them to have a linkage.
struct GrammarOperand {
  std::string kind;
  std::string quantifier;
};

struct GrammarInstruction {
  std::string opname;
  std::vector<std::string> aliases;
  uint32_t opcode = 0;
  std::vector<GrammarOperand> operands;
};

struct Grammar {
  std::vector<GrammarInstruction> instructions;
};

using namespace spirv_test;
using dxp::ComponentType;
using dxp::spirv::Component;
using dxp::spirv::InstructionInfo;
using dxp::spirv::kGlsl;
using dxp::spirv::kNone;
using dxp::spirv::ShaderProgram;

namespace {

constexpr uint32_t kFAdd = 129;
constexpr uint32_t kFMul = 133;
constexpr uint32_t kLoad = 61;
constexpr uint32_t kExp2 = kGlsl | 29;

// ── The table ───────────────────────────────────────────────────────────────

// The table's letters for the grammar's operands. What follows an operand with parameters of its own isn't told apart.
std::string LettersOf(const GrammarInstruction& instruction, bool glsl) {
  std::string letters = glsl ? "tr" : "";
  for (const GrammarOperand& operand : instruction.operands) {
    const std::string& kind = operand.kind;
    if (kind == "IdResultType") {
      letters += 't';
    } else if (kind == "IdResult") {
      letters += 'r';
    } else if (kind == "PairIdRefIdRef") {
      return letters + "i*";
    } else if (kind == "ImageOperands") {
      return letters + "l?i*";
    } else if ((kind == "Decoration" || kind == "ExecutionMode") && instruction.opname.ends_with("Id")) {
      return letters + "li*";
    } else if (kind == "LiteralContextDependentNumber" || kind == "LiteralSpecConstantOpInteger") {
      return letters + "l";
    } else if (kind == "LiteralString" || kind.starts_with("Pair") || kind == "MemoryAccess" || kind == "Decoration" || kind == "ExecutionMode") {
      return letters + "l*";
    } else {
      letters += (kind.starts_with("Id") ? "i" : "l") + operand.quantifier;
    }
  }
  return letters;
}

void CheckTable(const std::filesystem::path& folder) {
  const auto check = [&](const char* file, bool glsl) {
    Grammar grammar;
    std::string text;
    const auto error = glz::read_file_json<glz::opts{.error_on_unknown_keys = false}>(grammar, (folder / file).string(), text);
    Check(!error, std::string(file) + " is read");
    size_t checked = 0;
    for (const InstructionInfo& info : dxp::spirv::GetInstructionInfos()) {
      if ((info.opcode >= kGlsl) != glsl) continue;
      const uint32_t opcode = info.opcode & (kGlsl - 1);
      const std::string name = (glsl ? "" : "Op") + std::string(info.name.substr(glsl ? 5 : 0));
      const auto found = std::ranges::find_if(grammar.instructions, [&](const GrammarInstruction& instruction) {
        return instruction.opcode == opcode && (instruction.opname == name || std::ranges::contains(instruction.aliases, name));
      });
      Check(found != grammar.instructions.end(), std::format("{} is instruction {}", name, opcode));
      if (found == grammar.instructions.end()) continue;
      const std::string letters = LettersOf(*found, glsl);
      Check(letters == info.operands, std::format("{} has the operands {}, not {}", name, letters, info.operands));
      ++checked;
    }
    Check(checked > (glsl ? 60 : 300), std::string(file) + " is compared");
  };
  check("spirv.core.grammar.json", false);
  check("extinst.glsl.std.450.grammar.json", true);
}

// ── Modules ─────────────────────────────────────────────────────────────────

// A pixel shader with an input and an output.
std::string Module(const std::string& names, const std::string& globals, const std::string& body, const std::string& functions = "") {
  return R"(OpCapability Shader
%glsl = OpExtInstImport "GLSL.std.450"
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %in %out
OpExecutionMode %main OriginUpperLeft
)" + names
         +
         R"(OpDecorate %in Location 0
OpDecorate %out Location 0
%void = OpTypeVoid
%main_type = OpTypeFunction %void
%bool = OpTypeBool
%int = OpTypeInt 32 1
%float = OpTypeFloat 32
%vec2 = OpTypeVector %float 2
%vec4 = OpTypeVector %float 4
%in_pointer = OpTypePointer Input %vec4
%out_pointer = OpTypePointer Output %vec4
%local = OpTypePointer Function %vec4
%local_float = OpTypePointer Function %float
%private = OpTypePointer Private %vec4
%zero = OpConstant %int 0
%two = OpConstant %int 2
%half = OpConstant %float 0.5
%one = OpConstant %float 1
%in = OpVariable %in_pointer Input
%out = OpVariable %out_pointer Output
)" + globals
         + functions + R"(%main = OpFunction %void None %main_type
%entry = OpLabel
)" + body +
         R"(OpReturn
OpFunctionEnd
)";
}

std::string Names(std::initializer_list<const char*> names) {
  std::string text;
  for (const char* name : names) text += std::format("OpName %{0} \"{0}\"\n", name);
  return text;
}

ShaderProgram Load(const std::string& text, spv_target_env version = SPV_ENV_VULKAN_1_1) {
  const std::vector<uint8_t> bytes = Assemble(text, version);
  CheckValid(bytes, "the test's module");
  auto program = ShaderProgram::FromBytes(bytes);
  Check(program.has_value(), program ? "" : program.error());
  if (!program) std::exit(1);
  Check(program->Serialize() == bytes, "a module that isn't changed is written as it was");
  return std::move(*program);
}

void Finish(ShaderProgram& program, std::string_view what) {
  const auto committed = program.Commit();
  Check(committed.has_value(), std::string(what) + ": " + (committed ? "" : committed.error()));
  CheckValid(program.Serialize(), what);
}

uint32_t Count(const ShaderProgram& program, uint32_t opcode) {
  return static_cast<uint32_t>(std::ranges::count(program.Instructions(), opcode, &dxp::spirv::Instruction::opcode));
}

void CheckValues() {
  const ShaderProgram program = Load(Module(Names({"color", "sum", "swapped", "inserted", "extracted", "vector", "nothing"}),
                                            "%vector = OpConstantComposite %vec2 %half %one\n%nothing = OpConstantNull %vec2\n",
                                            R"(%color = OpLoad %vec4 %in
%sum = OpFAdd %vec4 %color %color
%swapped = OpVectorShuffle %vec4 %sum %color 5 2 1 0
%inserted = OpCompositeInsert %vec4 %half %swapped 1
%copy = OpCopyObject %vec4 %inserted
%pair = OpVectorShuffle %vec2 %copy %copy 3 1
%rebuilt = OpCompositeConstruct %vec4 %one %pair %half
%extracted = OpCompositeExtract %float %rebuilt 1
OpStore %out %rebuilt
)"));
  const uint32_t color = Named(program, "color");
  const uint32_t sum = Named(program, "sum");
  const uint32_t inserted = Named(program, "inserted");
  Check(program.Trace({inserted, {0}}) == Component{color, {1}}, "trace through a shuffle to its second vector");
  Check(program.Trace({inserted, {2}}) == Component{sum, {1}}, "trace through a shuffle to its first vector");
  Check(program.ConstantValue({inserted, {1}}) == 0.5, "trace to an inserted constant");
  Check(program.Trace({Named(program, "extracted")}) == Component{sum, {0}}, "trace through a vector made of vectors");
  Check(program.ConstantValue({Named(program, "vector"), {1}}) == 1.0, "a component of a constant vector");
  Check(program.ConstantValue({Named(program, "nothing"), {1}}) == 0.0, "a component of a null constant");
  Check(!program.ConstantValue({color, {0}}), "an input isn't constant");
  Check(program.ComponentsOf(color).size() == 4, "a vector's components");
  Check(program.ScalarType(program.ShapeOf(program.TypeOf(color))->scalar) == ComponentType::F32, "a vector's scalar type");
}

void CheckVariables() {
  const std::string names = Names({"color", "sum", "loaded", "part", "after_call", "kept", "twice", "maybe", "secret", "mixed"});
  const ShaderProgram program = Load(Module(names, R"(%shared = OpVariable %private Private
%own = OpVariable %private Private
%condition = OpConstantTrue %bool
)",
                                            R"(%whole = OpVariable %local Function
%some = OpVariable %local Function
%passed = OpVariable %local Function
%unset = OpVariable %local Function
%color = OpLoad %vec4 %in
%sum = OpFAdd %vec4 %color %color
OpStore %whole %sum
%element = OpAccessChain %local_float %whole %two
OpStore %element %half
%loaded = OpLoad %vec4 %whole
%z = OpAccessChain %local_float %whole %two
%part = OpLoad %float %z
OpStore %whole %color
OpStore %shared %sum
OpStore %own %sum
OpStore %passed %sum
%called = OpFunctionCall %void %callee %passed
%after_call = OpLoad %vec4 %shared
%kept = OpLoad %vec4 %own
%secret = OpLoad %vec4 %passed
OpStore %some %sum
OpSelectionMerge %merge None
OpBranchConditional %condition %then %merge
%then = OpLabel
OpStore %some %color
OpStore %unset %color
OpStore %shared %color
OpBranch %merge
%merge = OpLabel
%twice = OpLoad %vec4 %some
%maybe = OpLoad %vec4 %unset
%mixed = OpLoad %vec4 %shared
OpStore %out %twice
)",
                                            R"(%callee_type = OpTypeFunction %void %local
%callee = OpFunction %void None %callee_type
%parameter = OpFunctionParameter %local
%callee_entry = OpLabel
%argument = OpLoad %vec4 %parameter
OpStore %shared %argument
OpReturn
OpFunctionEnd
)"));
  const auto id = [&](const char* name) { return Named(program, name); };
  Check(program.Trace({id("loaded"), {1}}) == Component{id("sum"), {1}}, "a load gets what was stored");
  Check(program.ConstantValue({id("loaded"), {2}}) == 0.5, "a load gets the part that was stored later");
  Check(program.Trace({id("loaded")}).id == id("loaded"), "a whole value isn't one store's when a part was stored later");
  Check(program.ConstantValue({id("part")}) == 0.5, "a load of a part gets what was stored to it");
  Check(program.Trace({id("after_call"), {0}}).id == id("after_call"), "a call can write a variable of the module");
  Check(program.Trace({id("kept"), {0}}) == Component{id("sum"), {0}}, "a call doesn't write what only its caller writes");
  Check(program.Trace({id("secret"), {0}}).id == id("secret"), "a call can write what it gets a pointer to");
  Check(program.Trace({id("maybe"), {0}}).id == id("maybe"), "a variable that may not be written isn't followed");
  Check(program.Trace({id("twice"), {3}}).id == id("twice"), "two stores aren't one value");
  const auto merge = program.FindMerge({id("twice"), {3}});
  Check(merge && merge->kind == dxp::spirv::Merge::Kind::Variable && merge->sources.size() == 2 && std::ranges::contains(merge->sources, Component{id("sum"), {3}}) && std::ranges::contains(merge->sources, Component{id("color"), {3}}),
        "a load after two stores has both as sources");
  Check(!program.FindMerge({id("after_call"), {0}}), "what a call writes isn't known");
  Check(program.Trace({id("mixed"), {0}}).id == id("mixed") && !program.FindMerge({id("mixed"), {0}}), "neither when it is only one way to the load");
}

// A loop: the load at its top gets the store before it or the one of the last round.
const std::string kLoop = Module(Names({"color", "top", "next", "phi", "body", "bottom", "header"}), "%condition = OpConstantTrue %bool\n",
                                 R"(%value = OpVariable %local Function
%color = OpLoad %vec4 %in
OpStore %value %color
OpBranch %header
%header = OpLabel
%phi = OpPhi %vec4 %color %entry %next %bottom
%top = OpLoad %vec4 %value
OpLoopMerge %end %bottom None
OpBranch %body
%body = OpLabel
%next = OpFAdd %vec4 %top %phi
OpStore %value %next
OpBranchConditional %condition %bottom %end
%bottom = OpLabel
OpBranch %header
%end = OpLabel
%last = OpLoad %vec4 %value
OpStore %out %last
)");

void CheckControlFlow() {
  ShaderProgram program = Load(kLoop);
  const auto id = [&](const char* name) { return Named(program, name); };
  const auto top = program.FindMerge(program.Trace({id("top"), {0}}));
  Check(top && top->sources.size() == 2 && std::ranges::contains(top->sources, Component{id("next"), {0}}), "a loop's load has the last round's store as a source");
  const auto phi = program.FindMerge({id("phi"), {0}});
  Check(phi && phi->kind == dxp::spirv::Merge::Kind::Phi && phi->sources.size() == 2, "a phi's sources");
  const uint32_t next = program.FindDefinition(id("next"));
  Check(program.IsAvailable(id("color"), next), "a value of a block that dominates is available");
  Check(!program.IsAvailable(id("next"), program.FindDefinition(id("top"))), "a value of a later block isn't available");
  Check(program.Instructions()[program.BlockEnd(program.FindDefinition(id("top")))].opcode == 246, "a block's end is before its merge instruction");

  // The phi uses `next` at the end of `bottom`, which is after it.
  const auto scalar = program.ShapeOf(program.TypeOf(id("next")))->scalar;
  const uint32_t vec4 = program.AddVectorType(scalar, 4);
  Check(vec4 == program.TypeOf(id("next")), "the module's own type is used");
  const uint32_t doubled = program.Insert(next + 1, kFAdd, vec4, {id("next"), id("next")}, 1);
  const auto replaced = program.Replace(id("next"), doubled, next + 1, 1);
  Check(replaced.has_value(), replaced ? "" : replaced.error());
  Finish(program, "replace a value of a loop");

  ShaderProgram early = Load(kLoop);
  const uint32_t color = Named(early, "color");
  Check(!early.Replace(color, Named(early, "phi"), early.FindDefinition(Named(early, "next")), 1), "a use before the new value is an error");
}

const std::string kSimple = Module(Names({"color", "first", "second", "unused"}), "",
                                   R"(%color = OpLoad %vec4 %in
%first = OpFMul %vec4 %color %color
%second = OpFMul %vec4 %first %first
%unused = OpFMul %vec4 %color %first
OpStore %out %second
)");

void CheckChanges() {
  {
    ShaderProgram program = Load(kSimple);
    const uint32_t color = Named(program, "color");
    const uint32_t second = program.FindDefinition(Named(program, "second"));
    const uint32_t scalar = program.ShapeOf(program.TypeOf(color))->scalar;
    const uint32_t half = program.AddConstant(scalar, 0.5);
    Check(program.FindDefinition(half) != kNone, "the module's own constant is used");
    const uint32_t third = program.AddConstant(scalar, 1.0 / 3.0);
    Check(third == program.AddConstant(scalar, 1.0 / 3.0), "a new constant is added once");
    const std::vector<Component> components = {{color, {2}}, {Named(program, "first"), {0}}, {third}};
    const uint32_t vec3 = program.AddVectorType(scalar, 3);
    const uint32_t mixed = program.Compose(second, components, scalar);
    const uint32_t power = program.Insert(second, kExp2, vec3, {mixed});
    const std::vector<Component> all = {{power, {0}}, {power, {2}}, {color, {3}}, {color, {0}}};
    const uint32_t result = program.Compose(second, all, scalar);
    Check(program.Compose(second, program.ComponentsOf(color), scalar) == color, "a whole vector is used as it is");
    const std::vector<Component> reversed = {{color, {3}}, {color, {2}}, {color, {1}}, {color, {0}}};
    Check(program.Compose(second, reversed, scalar) != color, "a swizzled vector isn't");
    Check(program.Replace(Named(program, "second"), result, second, 0).has_value(), "replace a value");
    Finish(program, "replace a value with new ones");
    Check(Named(program, "second") == 0 && Count(program, kExp2) == 1, "what lost its last use is gone, with its name");
    Check(Named(program, "unused") != 0, "what was unused before stays");
  }
  {
    // second -> first -> color: all uses end at the last one, whichever is replaced first.
    ShaderProgram program = Load(kSimple);
    const uint32_t color = Named(program, "color");
    const uint32_t first = Named(program, "first");
    const uint32_t second = Named(program, "second");
    Check(program.Replace(second, first, program.FindDefinition(second), 1).has_value(), "replace with a value");
    Check(program.Replace(first, color, program.FindDefinition(first), 2).has_value(), "replace that value too");
    Check(!program.Replace(first, second, program.FindDefinition(second), 3), "replacing a value twice is an error");
    Finish(program, "replace a value with a replaced one");
    Check(Count(program, kFMul) == 1 && Named(program, "unused") != 0, "both are gone");
  }
  {
    ShaderProgram program = Load(kSimple);
    const uint32_t first = Named(program, "first");
    const uint32_t second = Named(program, "second");
    const uint32_t end = program.BlockEnd(program.FindDefinition(first));
    static_cast<void>(program.Replace(second, first, program.FindDefinition(second), 1));
    static_cast<void>(program.Replace(first, second, end, 2));
    Check(!program.Commit(), "values replaced with each other are an error");
  }
  {
    ShaderProgram program = Load(Module(Names({"color", "gone"}), "", R"(%color = OpLoad %vec4 %in
%again = OpLoad %vec4 %in
%gone = OpFMul %vec4 %again %again
OpStore %out %gone
)"));
    const uint32_t gone = Named(program, "gone");
    Check(program.Replace(gone, Named(program, "color"), program.FindDefinition(gone), 0).has_value(), "replace with an older value");
    Finish(program, "replace with an older value");
    Check(Count(program, kLoad) == 1, "what only the removed value used is gone too");
  }
  {
    // A decoration needs the constant that the removed instruction used.
    ShaderProgram program = Load(Module(Names({"gone", "scope"}) + "OpDecorateId %color UniformId %scope\n", "%uint = OpTypeInt 32 0\n%scope = OpConstant %uint 3\n",
                                        R"(%color = OpLoad %vec4 %in
%gone = OpIAdd %uint %scope %scope
%user = OpIAdd %uint %gone %gone
OpStore %out %color
)"),
                                 SPV_ENV_VULKAN_1_4);
    const uint32_t gone = Named(program, "gone");
    const uint32_t scope = Named(program, "scope");
    const uint32_t one = program.AddConstant(program.TypeOf(gone), 1.0);
    Check(program.Replace(gone, one, program.FindDefinition(gone), 0).has_value(), "replace with a constant");
    Finish(program, "replace with a constant");
    Check(program.FindDefinition(gone) == kNone && program.FindDefinition(scope) != kNone, "a constant a decoration uses stays");
  }
  {
    std::string text = kSimple;
    text.erase(text.find("%glsl"), text.find("OpMemoryModel") - text.find("%glsl"));
    ShaderProgram program = Load(text);
    const uint32_t second = program.FindDefinition(Named(program, "second"));
    const uint32_t power = program.Insert(second, kExp2, program.TypeOf(Named(program, "color")), {Named(program, "color")});
    Check(program.Replace(Named(program, "second"), power, second, 0).has_value(), "replace with a GLSL function");
    Finish(program, "import the GLSL functions");
  }
  {
    ShaderProgram program = Load(kSimple);
    const uint32_t color = Named(program, "color");
    const uint32_t first = program.FindDefinition(Named(program, "first"));
    program.SetOperand(program.FindDefinition(Named(program, "second")), 0, color);
    program.SetOperand(program.FindDefinition(Named(program, "second")), 1, color);
    program.SetOperand(program.FindDefinition(Named(program, "unused")), 1, color);
    Check(program.Instructions()[first].opcode == kFMul, "nothing moves before the commit");
    Check(program.Commit({Named(program, "first")}).has_value(), "commit");
    Check(Named(program, "first") != 0, "a kept value stays without uses");
    CheckValid(program.Serialize(), "a kept value");
  }
}

// ── Broken modules ──────────────────────────────────────────────────────────

// Asks for everything a recipe can ask for. It only has to end, and to stay inside the module.
void Visit(const ShaderProgram& program) {
  const uint32_t count = static_cast<uint32_t>(program.Instructions().size());
  for (uint32_t i = 0; i < count; ++i) {
    const dxp::spirv::Instruction& instruction = program.Instructions()[i];
    if (instruction.id == 0) continue;
    for (const Component& component : program.ComponentsOf(instruction.id)) {
      const Component traced = program.Trace(component);
      static_cast<void>(program.ConstantValue(traced));
      static_cast<void>(program.FindMerge(traced));
    }
    static_cast<void>(program.StoresTo(instruction.id));
    static_cast<void>(program.IsAvailable(instruction.id, count - 1));
    if (program.IsReachable(i)) {
      static_cast<void>(program.IsAvailable(instruction.id, program.BlockEnd(i)));
      static_cast<void>(program.VariablesBegin(i));
    }
  }
}

void CheckBroken(const std::string& text) {
  const std::vector<uint8_t> bytes = Assemble(text);
  const std::vector<uint32_t> words = ToWords(bytes);
  std::vector<bool> ends(words.size() + 1);  // Of instructions.
  for (size_t at = 5; at <= words.size(); at += at < words.size() ? words[at] >> 16 : 1) ends[at] = true;
  for (size_t size = 0; size < bytes.size(); ++size) {
    const auto program = ShaderProgram::FromBytes(std::span(bytes).first(size));
    const bool inside = size > 20 && !(size % 4 == 0 && ends[size / 4]);
    Check(!program && (!inside || program.error().contains("cut short")), std::format("a module cut at byte {} is rejected", size));
  }
  size_t rejected = 0;
  for (size_t i = 0; i < words.size(); ++i) {
    for (const uint32_t value : {0U, 1U, 0xFFFFFFFFU, 0x7FFFFFFFU, words[i] + 1, words[i] - 1, words[i] ^ 0x10000U, words[i] ^ 0x20U}) {
      std::vector<uint32_t> changed = words;
      changed[i] = value;
      auto program = ShaderProgram::FromBytes(ToBytes(changed));
      if (!program) {
        ++rejected;
        Check(!program.error().empty(), "a broken module has a message");
        continue;
      }
      Visit(*program);
      const auto& instructions = program->Instructions();
      for (uint32_t at = 0; at < instructions.size(); ++at) {
        if (instructions[at].opcode != kFMul && instructions[at].opcode != kFAdd && instructions[at].opcode != kLoad) continue;
        static_cast<void>(program->Replace(instructions[at].id, instructions[at].operands[0], at, 0));
      }
      static_cast<void>(program->Commit());
    }
  }
  Check(rejected > words.size(), "broken modules are rejected");
}

void CheckRejected(const std::string& text, const std::string& from, const std::string& to, std::string_view message) {
  std::string changed = text;
  changed.replace(changed.find(from), from.size(), to);
  const auto program = ShaderProgram::FromBytes(Assemble(changed));
  Check(!program && program.error().contains(message), std::format("\"{}\" instead of \"{}\" is rejected", to, from));
}

void CheckMessages() {
  for (const auto& [decoration, name] : {std::pair(std::vector<uint32_t>{2U << 16 | 71U, 1}, "OpDecorate"), std::pair(std::vector<uint32_t>{3U << 16 | 72U, 1, 0}, "OpMemberDecorate")}) {
    std::vector<uint32_t> words = ToWords(Assemble(kSimple));
    words.insert(words.begin() + 5, decoration.begin(), decoration.end());
    const auto program = ShaderProgram::FromBytes(ToBytes(words));
    Check(!program && program.error() == std::format("an {} is too short", name), std::format("an {} without its decoration is rejected", name));
  }
  CheckRejected(kLoop, "OpBranch %body", "OpBranch %next", "a branch goes to");
  CheckRejected(kLoop, "OpBranch %body\n", "", "a block has no end");
  CheckRejected(kLoop, "OpFunctionEnd\n", "", "its last function has no end");
  CheckRejected(kLoop, "OpMemoryModel Logical GLSL450\n", "", "no memory model");

  std::vector<uint32_t> words = ToWords(Assemble(kSimple));
  const auto multiply = std::ranges::find(words, (5U << 16) | kFMul);
  multiply[7] = multiply[2];
  const auto twice = ShaderProgram::FromBytes(ToBytes(words));
  Check(!twice && twice.error().contains("defined twice"), "an id with two definitions is rejected");
  words[3] = 0xFFFFFFFF;
  const auto large = ShaderProgram::FromBytes(ToBytes(words));
  Check(!large && large.error().contains("bound"), "a module with too many ids is rejected");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: spirv_program_test <folder of the grammar files>\n";
    return 1;
  }
  CheckTable(argv[1]);
  CheckValues();
  CheckVariables();
  CheckControlFlow();
  CheckChanges();
  CheckMessages();
  CheckBroken(kLoop);
  CheckBroken(kSimple);
  if (failures == 0) std::cout << "spirv_program_test passed\n";
  return failures == 0 ? 0 : 1;
}
