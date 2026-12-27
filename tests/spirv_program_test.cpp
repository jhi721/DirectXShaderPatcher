// The SPIR-V module editor: its instruction table against SPIRV-Headers' grammar, reading, writing and changing modules,
// and modules that are cut short or broken.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include <glaze/glaze.hpp>

#include "src/dxp/spirv/InstructionInfo.hpp"
#include "tests/helper/SpirvInterpreter.hpp"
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

struct GrammarEnumerant {
  std::string enumerant;
  std::vector<std::string> aliases;
  glz::raw_json value;  // A number, or a text for a bit.
  std::vector<std::string> capabilities;
};

struct GrammarKind {
  std::string kind;
  std::vector<GrammarEnumerant> enumerants;
};

struct Grammar {
  std::vector<GrammarInstruction> instructions;
  std::vector<GrammarKind> operand_kinds;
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
constexpr uint32_t kStore = 62;
constexpr uint32_t kAccessChain = 65;
constexpr uint32_t kImageWrite = 99;
constexpr uint32_t kMemoryBarrier = 225;
constexpr uint32_t kKill = 252;
constexpr uint32_t kFunction = 54;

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

// ── Capabilities and extensions ─────────────────────────────────────────────

ShaderProgram Declaring(const std::string& capability) {
  auto program = ShaderProgram::FromBytes(Assemble("OpCapability " + capability + "\nOpMemoryModel Logical GLSL450\n%void = OpTypeVoid\n%type = OpTypeFunction %void\n%main = OpFunction %void None %type\n%entry = OpLabel\nOpReturn\nOpFunctionEnd\n", SPV_ENV_UNIVERSAL_1_6));
  Check(program.has_value(), program ? "" : program.error());
  return std::move(*program);
}

// What the grammar says a capability brings along is a set the editor may know only a part of.
void CheckCapabilities(const std::filesystem::path& folder) {
  Grammar grammar;
  std::string text;
  static_cast<void>(glz::read_file_json<glz::opts{.error_on_unknown_keys = false}>(grammar, (folder / "spirv.core.grammar.json").string(), text));
  const auto kind = std::ranges::find(grammar.operand_kinds, "Capability", &GrammarKind::kind);
  Check(kind != grammar.operand_kinds.end(), "the grammar has capabilities");
  if (kind == grammar.operand_kinds.end()) return;
  std::map<std::string, const GrammarEnumerant*> all;
  for (const GrammarEnumerant& it : kind->enumerants) all[it.enumerant] = &it;
  const auto number = [&](const std::string& name) { return static_cast<uint32_t>(std::stoul(all.at(name)->value.str)); };
  size_t known = 0;
  for (const auto& [name, enumerant] : all) {
    std::vector<std::string> brought = {name};
    for (size_t i = 0; i < brought.size(); ++i) {
      for (const std::string& next : all.at(brought[i])->capabilities) {
        if (!std::ranges::contains(brought, next)) brought.push_back(next);
      }
    }
    const ShaderProgram program = Declaring(name);
    for (const auto& [other, unused] : all) {
      if (!program.HasCapability(number(other))) continue;
      Check(std::ranges::contains(brought, other), std::format("{} doesn't bring {} along", name, other));
      ++known;
    }
  }
  Check(known > all.size() + 10, "some capabilities bring others along");
  for (const auto& [name, brought] : {std::pair("Image1D", "Sampled1D"), std::pair("ImageBuffer", "SampledBuffer"), std::pair("ImageCubeArray", "SampledCubeArray"), std::pair("MultiViewport", "Geometry"), std::pair("ShaderViewportIndexLayerEXT", "Geometry")}) {
    Check(Declaring(name).HasCapability(number(brought)), std::format("{} brings {} along", name, brought));
  }
}

std::vector<uint32_t> Opcodes(const ShaderProgram& program, size_t count) {
  std::vector<uint32_t> opcodes;
  for (const auto& instruction : program.Instructions().first(count)) opcodes.push_back(instruction.opcode);
  return opcodes;
}

void CheckDeclarations() {
  constexpr uint32_t kGeometry = 2;
  constexpr uint32_t kSampledBuffer = 46;
  constexpr uint32_t kImageBuffer = 47;
  constexpr uint32_t kExtension = 10;
  constexpr uint32_t kImport = 11;
  constexpr uint32_t kMemoryModel = 14;
  constexpr uint32_t kCapability = 17;
  const std::string simple = Module(Names({"color", "second"}), "", "%color = OpLoad %vec4 %in\n%second = OpFMul %vec4 %color %color\nOpStore %out %second\n");
  std::string no_import = simple;
  no_import.erase(no_import.find("%glsl"), no_import.find("OpMemoryModel") - no_import.find("%glsl"));
  for (const spv_target_env version : kVersions) {
    // All sections are empty, and get what they need in one commit, whatever comes first.
    ShaderProgram program = Load(no_import, version);
    const uint32_t second = program.FindDefinition(Named(program, "second"));
    const uint32_t color = Named(program, "color");
    const uint32_t power = program.Insert(second, kExp2, program.TypeOf(color), {color});
    Check(program.Replace(Named(program, "second"), power, second, 0).has_value(), "replace with a GLSL function");
    Check(!program.HasExtension("SPV_KHR_storage_buffer_storage_class") && program.AddExtension("SPV_KHR_storage_buffer_storage_class"), "a new extension is added");
    Check(program.HasExtension("SPV_KHR_storage_buffer_storage_class") && !program.AddExtension("SPV_KHR_storage_buffer_storage_class"), "but once");
    Check(!program.HasCapability(kImageBuffer) && program.AddCapability(kImageBuffer), "a new capability is added");
    Check(!program.AddCapability(kImageBuffer) && !program.AddCapability(kSampledBuffer), "but once, and not what it brings along");
    Check(!program.AddCapability(1), "nor what the module has");
    Finish(program, "declare in empty sections");
    Check(Opcodes(program, 5) == std::vector<uint32_t>{kCapability, kCapability, kExtension, kImport, kMemoryModel}, "each is in its section");
    Check(!program.AddCapability(kImageBuffer) && !program.AddExtension("SPV_KHR_storage_buffer_storage_class"), "neither again after a commit");

    // Into sections that have something.
    Check(program.AddExtension("SPV_KHR_multiview") && program.AddCapability(kGeometry), "a second one of each");
    Finish(program, "declare in sections in use");
    Check(Opcodes(program, 7) == std::vector<uint32_t>{kCapability, kCapability, kCapability, kExtension, kExtension, kImport, kMemoryModel}, "each is at the end of its section");
    Check(program.AddedCapabilities() == std::vector<uint32_t>{kImageBuffer, kGeometry}, "the added capabilities");
    Check(program.AddedExtensions() == std::vector<std::string>{"SPV_KHR_storage_buffer_storage_class", "SPV_KHR_multiview"}, "the added extensions");
    const auto read = ShaderProgram::FromBytes(program.Serialize());
    Check(read && read->HasExtension("SPV_KHR_multiview") && read->HasExtension("SPV_KHR_storage_buffer_storage_class") && read->HasCapability(kSampledBuffer), "a module's own are known");
    Check(read && read->AddedCapabilities().empty() && read->AddedExtensions().empty(), "and aren't added ones");
  }
}

// ── Instructions without a result ───────────────────────────────────────────

const std::string kEffects = Module(Names({"color", "first", "second", "last", "own", "shared", "out"}), "%shared = OpVariable %private Private\n",
                                    R"(%own = OpVariable %local Function
%color = OpLoad %vec4 %in
OpStore %own %color
OpStore %shared %color
%first = OpLoad %vec4 %own
%second = OpLoad %vec4 %shared
%last = OpFAdd %vec4 %first %second
OpStore %out %last
)");

void CheckStores() {
  for (const spv_target_env version : kVersions) {
    // From 1.4 on the entry point lists the private variable too.
    const std::string text = version == SPV_ENV_UNIVERSAL_1_0 ? kEffects : std::string(kEffects).replace(kEffects.find("%in %out\n"), 9, "%in %out %shared\n");
    ShaderProgram program = Load(text, version);
    const auto id = [&](const char* name) { return Named(program, name); };
    const uint32_t color = id("color");
    const uint32_t scalar = program.ShapeOf(program.TypeOf(color))->scalar;
    Check(program.Trace({id("first"), {1}}) == Component{color, {1}} && program.Trace({id("second"), {1}}) == Component{color, {1}}, "the module's own stores");

    // The whole of one variable, and a component of the other. Nothing else uses the values.
    const uint32_t first = program.FindDefinition(id("first"));
    const uint32_t doubled = program.Insert(first, kFAdd, program.TypeOf(color), {color, color});
    Check(program.Insert(first, kStore, 0, {id("own"), doubled}) == 0, "a store has no id");
    const uint32_t pointer = program.AddType(32, {6, scalar});
    const uint32_t index = program.AddConstant(program.AddType(21, {32, 1}), 1.0);
    const uint32_t part = program.Insert(first, kAccessChain, pointer, {id("shared"), index});
    program.Insert(first, kStore, 0, {part, program.AddConstant(scalar, 0.25)});
    Finish(program, "insert stores");
    Check(Count(program, kStore) == 5 && program.FindDefinition(doubled) != kNone && program.FindDefinition(part) != kNone, "stores stay, with what only they use");
    Check(program.Trace({id("first"), {1}}) == Component{doubled, {1}}, "a later step sees the store of a value");
    Check(program.ConstantValue({id("second"), {1}}) == 0.25, "and of a component");
    Check(program.Trace({id("second"), {0}}) == Component{color, {0}}, "which leaves the others");
    Check(program.StoresTo(id("own")).size() == 2 && program.StoresTo(id("shared")).size() == 2, "all stores to a variable");

    // An output, in another commit.
    program.Insert(program.BlockEnd(program.FindDefinition(id("last"))), kStore, 0, {id("out"), doubled});
    Finish(program, "store after another commit");
    Check(Count(program, kStore) == 6, "another store");
  }

  // A rewrite can store the value it replaces, which then has no other use.
  ShaderProgram stored = Load(Module(Names({"color", "old", "own"}), "", "%own = OpVariable %local Function\n%color = OpLoad %vec4 %in\n%old = OpFMul %vec4 %color %color\nOpStore %out %old\n"));
  const uint32_t old = Named(stored, "old");
  const uint32_t after_old = stored.FindDefinition(old) + 1;
  stored.Insert(after_old, kStore, 0, {Named(stored, "own"), old}, 1);
  Check(stored.Replace(old, Named(stored, "color"), after_old, 1).has_value(), "replace a stored value");
  Finish(stored, "store a replaced value");
  Check(stored.FindDefinition(old) != kNone && stored.StoresTo(Named(stored, "own")).size() == 1, "a store keeps the value it writes");

  // One way through the shader gets the inserted store, so there are two sources.
  ShaderProgram loop = Load(kLoop);
  const uint32_t next = loop.FindDefinition(Named(loop, "next"));
  const uint32_t top = Named(loop, "top");
  const auto before = loop.FindMerge(loop.Trace({top, {0}}));
  const uint32_t color = Named(loop, "color");
  const uint32_t value = loop.Instructions()[loop.FindDefinition(top)].operands[0];
  const uint32_t half = loop.Insert(loop.BlockEnd(next), kFMul, loop.TypeOf(color), {color, color});
  loop.Insert(loop.BlockEnd(next), kStore, 0, {value, half});
  Finish(loop, "store in a loop");
  const auto after = loop.FindMerge(loop.Trace({Named(loop, "top"), {0}}));
  Check(before && after && after->sources.size() == 2 && std::ranges::contains(after->sources, Component{half, {0}}), "a loop's load gets the inserted store of the last round");
}

void CheckOtherEffects() {
  for (const spv_target_env version : kVersions) {
    std::string text = Module(Names({"color", "image", "at"}) + "OpDecorate %image DescriptorSet 0\nOpDecorate %image Binding 1\n",
                              "%ivec2 = OpTypeVector %int 2\n%at = OpConstantComposite %ivec2 %zero %two\n%image_type = OpTypeImage %float 2D 0 0 0 2 Rgba16f\n"
                              "%image_pointer = OpTypePointer UniformConstant %image_type\n%image = OpVariable %image_pointer UniformConstant\n",
                              "%color = OpLoad %vec4 %in\nOpStore %out %color\n");
    if (version != SPV_ENV_UNIVERSAL_1_0) text.replace(text.find("%in %out\n"), 9, "%in %out %image\n");
    ShaderProgram program = Load(text, version);
    const uint32_t color = Named(program, "color");
    const uint32_t end = program.BlockEnd(program.FindDefinition(color));
    const uint32_t doubled = program.Insert(end, kFAdd, program.TypeOf(color), {color, color});
    const uint32_t image = program.Insert(end, kLoad, program.Instructions()[program.FindDefinition(program.TypeOf(Named(program, "image")))].operands[1], {Named(program, "image")});
    program.Insert(end, kImageWrite, 0, {image, Named(program, "at"), doubled});
    const uint32_t integer = program.AddType(21, {32, 1});
    program.Insert(end, kMemoryBarrier, 0, {program.AddConstant(integer, 1.0), program.AddConstant(integer, 2048.0 + 8.0)});
    Finish(program, "write an image");
    Check(Count(program, kImageWrite) == 1 && Count(program, kMemoryBarrier) == 1 && program.FindDefinition(doubled) != kNone, "a write and a barrier stay, with what they use");
  }
}

// The outputs' numbers, none for a pixel that is discarded.
std::vector<double> Draw(const ShaderProgram& program, uint32_t seed) {
  std::vector<double> numbers;
  for (const auto& [id, value] : Interpreter(program, seed).Run()) {
    for (const Value& part : value.parts) numbers.push_back(part.number);
  }
  return numbers;
}

void CheckKill() {
  constexpr uint32_t kLessThan = 184;
  for (const spv_target_env version : kVersions) {
    for (const std::string* text : {&kSimple, &kLoop}) {
      const ShaderProgram old = Load(*text, version);
      ShaderProgram program = Load(*text, version);
      const uint32_t color = Named(program, "color");
      const uint32_t scalar = program.ShapeOf(program.TypeOf(color))->scalar;
      const uint32_t half = program.AddConstant(scalar, 0.5);
      // In the loop the second one is in its body.
      const uint32_t first = program.FindDefinition(color) + 1;
      const uint32_t second = program.FindDefinition(Named(program, text == &kSimple ? "second" : "next"));
      for (const auto& [before, component] : {std::pair(first, 0U), std::pair(second, 1U)}) {
        const uint32_t number = program.Compose(before, std::vector<Component>{{color, {component}}}, scalar);
        program.InsertKill(before, program.Insert(before, kLessThan, program.AddType(20, {}), {number, half}));
      }
      Finish(program, "discard pixels");
      Check(Count(program, kKill) == 1 && Count(program, kFunction) == Count(old, kFunction) + 1, "all use one function");
      if (text == &kLoop) continue;  // Its condition is constant, it doesn't end.
      uint32_t killed = 0;
      for (uint32_t seed = 1; seed <= 24; ++seed) {
        const std::map<uint32_t, Value> outputs = Interpreter(old, seed).Run();
        const std::vector<double> drawn = Draw(program, seed);
        killed += static_cast<uint32_t>(drawn.empty());
        Check(drawn.empty() || drawn == Draw(old, seed), "a pixel that stays is as it was");
        // `second` is the input to the power of 4.
        const auto root = [&](size_t i) { return std::sqrt(std::sqrt(outputs.begin()->second.parts.at(i).number)); };
        if (!drawn.empty()) Check(root(0) > 0.499 && root(1) > 0.499, "a dark pixel is discarded");
      }
      Check(killed > 0 && killed < 24, "some pixels are discarded");

      // Another commit uses the function that is there.
      program.InsertKill(program.FindDefinition(Named(program, "second")), program.AddConstant(program.AddType(20, {}), 0.0));
      Finish(program, "discard in another commit");
      Check(Count(program, kKill) == 1, "the function stays the only one");
    }
  }
}

void CheckMisplaced() {
  const auto fails = [](const std::string& text, const auto& change, std::string_view message) {
    ShaderProgram program = Load(text);
    change(program);
    const auto committed = program.Commit();
    Check(!committed && committed.error() == message, std::format("\"{}\" is the error, not \"{}\"", message, committed ? "none" : committed.error()));
  };
  constexpr std::string_view kOutside = "an instruction is inserted outside of a block";
  constexpr std::string_view kEnds = "an instruction that ends a block is inserted into one";
  fails(kSimple, [](ShaderProgram& program) { program.Insert(program.FindDefinition(Named(program, "second")), kKill, 0, {}); }, kEnds);
  fails(kSimple, [](ShaderProgram& program) { program.Insert(program.FirstFunction() + 1, 0, 0, {}); }, kOutside);
  fails(kLoop, [](ShaderProgram& program) { program.Insert(program.FindDefinition(Named(program, "body")), 0, 0, {}); }, kOutside);
  fails(kSimple, [](ShaderProgram& program) { program.Insert(static_cast<uint32_t>(program.Instructions().size()), 0, 0, {}); }, kOutside);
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
  CheckCapabilities(argv[1]);
  CheckDeclarations();
  CheckStores();
  CheckOtherEffects();
  CheckKill();
  CheckMisplaced();
  CheckMessages();
  CheckBroken(kLoop);
  CheckBroken(kSimple);
  if (failures == 0) std::cout << "spirv_program_test passed\n";
  return failures == 0 ? 0 : 1;
}
