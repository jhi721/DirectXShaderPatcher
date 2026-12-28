// SPIR-V recipes: the calculations that recipes emit. Every instruction that can be emitted has a case here, and a place in
// the table of docs/spirv_arithmetic.md.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <iostream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "src/dxp/spirv/InstructionInfo.hpp"
#include "tests/helper/SpirvRecipeHelper.hpp"

using namespace spirv_test;
using dxp::spirv::FindInstructionInfo;
using dxp::spirv::Instruction;
using dxp::spirv::InstructionInfo;

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kNan = std::numeric_limits<double>::quiet_NaN();

/// @brief A value in YAML: `F32("1")`, `F32("[1, 2]")`.
std::string Typed(const std::string& value, const std::string& type) { return std::format("{{constant: {}, type: {}}}", value, type); }
std::string F16(const std::string& value) { return Typed(value, "F16"); }
std::string F32(const std::string& value) { return Typed(value, "F32"); }
std::string F64(const std::string& value) { return Typed(value, "F64"); }
std::string I32(const std::string& value) { return Typed(value, "I32"); }
std::string U32(const std::string& value) { return Typed(value, "U32"); }
std::string Any(const std::string& value) { return std::format("{{constant: {}}}", value); }
std::string Op(const std::string& op, const std::string& operands, const std::string& type = "") {
  return std::format("{{op: {}, operands: [{}]{}}}", op, operands, type.empty() ? "" : ", type: " + type);
}
std::string Bits(const std::string& value) { return Op("Bitcast", U32(value), "F32"); }
std::string Bool(const std::string& value) { return Op("INotEqual", U32(value) + ", " + Any("0")); }

const std::string kNanBits = Bits("2143289344");
const std::string kInfBits = Bits("2139095040");

struct Case {
  std::string op;
  std::vector<std::string> operands;
  std::string type;              ///< Of a conversion.
  char result = 'f';             ///< `f`, `i`, `u`, `b`, or `d` for a float of another size.
  std::vector<double> expected;  ///< Of the instruction. Empty for one that can't run for a single pixel.
  std::string made;              ///< The instruction with the result, when it isn't `op`.
};

/// @brief One with the edges of its range where that says something.
const std::vector<Case>& Cases() {
  static const std::vector<Case> cases = {
      // Floats.
      {"FNegate", {F32("[1.5, -2]")}, "", 'f', {-1.5, 2}},
      {"FAdd", {F32("[1.5, -2]"), Any("0.25")}, "", 'f', {1.75, -1.75}},
      {"FSub", {F32("1.5"), Any("2")}, "", 'f', {-0.5}},
      {"FMul", {F32("[1.5, 2, 3]"), Any("2")}, "", 'f', {3, 4, 6}},
      {"FDiv", {F32("1"), F32("[4, 0]")}, "", 'f', {0.25, kInf}},
      {"FRem", {F32("[5.5, -5.5]"), Any("2")}, "", 'f', {1.5, -1.5}},
      {"FMod", {F32("[5.5, -5.5]"), Any("2")}, "", 'f', {1.5, 0.5}},
      {"Dot", {F32("[1, 2, 3]"), F32("[4, 5, 6]")}, "", 'f', {32}},
      {"mad", {F32("2"), Any("3"), Any("4")}, "", 'f', {10}, "FAdd"},
      {"saturate", {Op("CompositeConstruct", F32("[-1, 0.5, 2]") + ", " + kNanBits)}, "", 'f', {0, 0.5, 1, 0}, "GLSL.NClamp"},
      {"GLSL.Fma", {F32("2"), Any("3"), Any("4")}, "", 'f', {10}},
      {"GLSL.Round", {F32("[1.25, -1.75]")}, "", 'f', {1, -2}},
      {"GLSL.RoundEven", {F32("[2.5, 3.5]")}, "", 'f', {2, 4}},
      {"GLSL.Trunc", {F32("[2.5, -3.5]")}, "", 'f', {2, -3}},
      {"GLSL.Floor", {F32("[2.5, -3.5]")}, "", 'f', {2, -4}},
      {"GLSL.Ceil", {F32("[2.5, -3.5]")}, "", 'f', {3, -3}},
      {"GLSL.Fract", {F32("[2.75, -3.75]")}, "", 'f', {0.75, 0.25}},
      {"GLSL.FAbs", {F32("[2.5, -3.5]")}, "", 'f', {2.5, 3.5}},
      {"GLSL.FSign", {F32("[2.5, -3.5, 0]")}, "", 'f', {1, -1, 0}},
      {"GLSL.Radians", {F32("180")}, "", 'f', {3.14159265}},
      {"GLSL.Degrees", {F32("3.14159265")}, "", 'f', {180}},
      {"GLSL.Sin", {F32("1")}, "", 'f', {0.84147098}},
      {"GLSL.Cos", {F32("1")}, "", 'f', {0.54030231}},
      {"GLSL.Tan", {F32("1")}, "", 'f', {1.55740772}},
      {"GLSL.Asin", {F32("0.5")}, "", 'f', {0.52359878}},
      {"GLSL.Acos", {F32("0.5")}, "", 'f', {1.04719755}},
      {"GLSL.Atan", {F32("1")}, "", 'f', {0.78539816}},
      {"GLSL.Sinh", {F32("1")}, "", 'f', {1.17520119}},
      {"GLSL.Cosh", {F32("1")}, "", 'f', {1.54308063}},
      {"GLSL.Tanh", {F32("1")}, "", 'f', {0.76159416}},
      {"GLSL.Asinh", {F32("1")}, "", 'f', {0.88137359}},
      {"GLSL.Acosh", {F32("2")}, "", 'f', {1.31695790}},
      {"GLSL.Atanh", {F32("0.5")}, "", 'f', {0.54930614}},
      {"GLSL.Atan2", {F32("1"), Any("-1")}, "", 'f', {2.35619449}},
      {"GLSL.Pow", {F32("2"), Any("10")}, "", 'f', {1024}},
      {"GLSL.Exp", {F32("1")}, "", 'f', {2.71828183}},
      {"GLSL.Log", {F32("10")}, "", 'f', {2.30258509}},
      {"GLSL.Exp2", {F32("[3, -1]")}, "", 'f', {8, 0.5}},
      {"GLSL.Log2", {F32("[8, 0.5]")}, "", 'f', {3, -1}},
      {"GLSL.Sqrt", {F32("16")}, "", 'f', {4}},
      {"GLSL.InverseSqrt", {F32("16")}, "", 'f', {0.25}},
      {"GLSL.FMin", {F32("[1, 5]"), Any("3")}, "", 'f', {1, 3}},
      {"GLSL.FMax", {F32("[1, 5]"), Any("3")}, "", 'f', {3, 5}},
      {"GLSL.FClamp", {F32("[1, 3, 9]"), Any("2"), Any("4")}, "", 'f', {2, 3, 4}},
      {"GLSL.NMin", {kNanBits, F32("[1, 5]")}, "", 'f', {1, 5}},
      {"GLSL.NMax", {F32("[1, 5]"), kNanBits}, "", 'f', {1, 5}},
      {"GLSL.NClamp", {kNanBits, F32("[2, 3]"), Any("4")}, "", 'f', {2, 3}},
      {"GLSL.FMix", {F32("2"), Any("4"), Any("0.25")}, "", 'f', {2.5}},
      {"GLSL.Step", {F32("2"), F32("[1, 2, 3]")}, "", 'f', {0, 1, 1}},
      {"GLSL.SmoothStep", {F32("0"), Any("2"), F32("[0.5, 3]")}, "", 'f', {0.15625, 1}},
      {"GLSL.ModfStruct", {F32("-2.75")}, "", 'f', {-0.75, -2}},
      {"GLSL.FrexpStruct", {F32("12")}, "", 'f', {0.75, 4}},
      {"GLSL.Ldexp", {F32("[0.75, 3]"), Any("[4, -1]")}, "", 'f', {12, 1.5}},
      {"GLSL.Length", {F32("[3, 4]")}, "", 'f', {5}},
      {"GLSL.Distance", {F32("[4, 6, 1]"), F32("[1, 2, 1]")}, "", 'f', {5}},
      {"GLSL.Cross", {F32("[1, 2, 3]"), F32("[4, 5, 6]")}, "", 'f', {-3, 6, -3}},
      {"GLSL.Normalize", {F32("[3, 4]")}, "", 'f', {0.6, 0.8}},
      {"GLSL.FaceForward", {F32("[1, 2]"), F32("[1, 0]"), F32("[3, 1]")}, "", 'f', {-1, -2}},
      {"GLSL.Reflect", {F32("[1, -1]"), F32("[0, 1]")}, "", 'f', {1, 1}},
      {"GLSL.Refract", {F32("[0.6, -0.8]"), F32("[0, 1]"), Any("0.5")}, "", 'f', {0.3, -0.95393920}},
      {"IsNan", {Op("CompositeConstruct", kNanBits + ", " + kInfBits + ", " + F32("1"))}, "", 'b', {1, 0, 0}},
      {"IsInf", {Op("CompositeConstruct", kNanBits + ", " + kInfBits + ", " + F32("1"))}, "", 'b', {0, 1, 0}},

      // Integers.
      {"SNegate", {I32("[5, -5]")}, "", 'i', {-5, 5}},
      {"IAdd", {U32("4294967295"), Any("2")}, "", 'u', {1}},
      {"ISub", {U32("1"), Any("2")}, "", 'u', {4294967295}},
      {"IMul", {U32("65537"), Any("65537")}, "", 'u', {131073}},
      {"UDiv", {U32("4294967295"), Any("2")}, "", 'u', {2147483647}},
      {"SDiv", {I32("-7"), Any("2")}, "", 'i', {-3}},
      {"UMod", {U32("4294967295"), Any("10")}, "", 'u', {5}},
      {"SRem", {I32("-7"), Any("3")}, "", 'i', {-1}},
      {"SMod", {I32("-7"), Any("3")}, "", 'i', {2}},
      {"udiv", {U32("[7, 7]"), U32("[2, 0]")}, "", 'u', {3, 4294967295}, "Select"},
      {"umod", {U32("7"), U32("[4, 0]")}, "", 'u', {3, 4294967295}, "Select"},
      {"ShiftRightLogical", {U32("4026531840"), Any("[4, 31]")}, "", 'u', {251658240, 1}},
      {"ShiftRightArithmetic", {I32("-16"), Any("[2, 31]")}, "", 'i', {-4, -1}},
      {"ShiftLeftLogical", {U32("3"), Any("[4, 31]")}, "", 'u', {48, 2147483648}},
      {"BitwiseOr", {U32("12"), Any("10")}, "", 'u', {14}},
      {"BitwiseXor", {U32("12"), Any("10")}, "", 'u', {6}},
      {"BitwiseAnd", {U32("12"), Any("10")}, "", 'u', {8}},
      {"Not", {U32("12")}, "", 'u', {4294967283}},
      {"BitFieldInsert", {U32("4294967295"), U32("[5, 0]"), Any("4"), Any("8")}, "", 'u', {4294963295, 4294963215}},
      {"BitFieldSExtract", {I32("[240, 112]"), Any("4"), Any("4")}, "", 'i', {-1, 7}},
      {"BitFieldUExtract", {U32("[4660, 65535]"), Any("4"), U32("8")}, "", 'u', {35, 255}},
      {"BitReverse", {U32("305419896")}, "", 'u', {510274632}},
      {"BitCount", {U32("[255, 0, 4294967295]")}, "", 'u', {8, 0, 32}},
      {"GLSL.FindILsb", {U32("[24, 0]")}, "", 'u', {3, 4294967295}},
      {"GLSL.FindUMsb", {U32("[268435456, 0]")}, "", 'u', {28, 4294967295}},
      {"GLSL.FindSMsb", {I32("[24, -24, -1]")}, "", 'i', {4, 4, -1}},
      {"IAddCarry", {U32("4294967295"), Any("2")}, "", 'u', {1, 1}},
      {"ISubBorrow", {U32("1"), Any("2")}, "", 'u', {4294967295, 1}},
      {"UMulExtended", {U32("4294967295"), Any("4")}, "", 'u', {4294967292, 3}},
      {"SMulExtended", {I32("-1"), Any("4")}, "", 'i', {-4, -1}},
      {"SDot", {U32("4294836225"), Any("50529027")}, "", 'u', {4294967290}},
      {"UDot", {U32("4294836225"), Any("50529027")}, "", 'u', {1530}},
      {"GLSL.SAbs", {I32("[5, -5]")}, "", 'i', {5, 5}},
      {"GLSL.SSign", {I32("[5, -5, 0]")}, "", 'i', {1, -1, 0}},
      {"GLSL.UMin", {U32("4294967295"), Any("1")}, "", 'u', {1}},
      {"GLSL.SMin", {I32("-1"), Any("1")}, "", 'i', {-1}},
      {"GLSL.UMax", {U32("4294967295"), Any("1")}, "", 'u', {4294967295}},
      {"GLSL.SMax", {I32("-1"), Any("1")}, "", 'i', {1}},
      {"GLSL.UClamp", {U32("[1, 4294967295]"), Any("2"), Any("4")}, "", 'u', {2, 4}},
      {"GLSL.SClamp", {I32("[-9, 9]"), Any("-2"), Any("4")}, "", 'i', {-2, 4}},

      // Bools and comparisons.
      {"LogicalEqual", {Bool("[0, 0, 1, 1]"), Bool("[0, 1, 0, 1]")}, "", 'b', {1, 0, 0, 1}},
      {"LogicalNotEqual", {Bool("[0, 0, 1, 1]"), Bool("[0, 1, 0, 1]")}, "", 'b', {0, 1, 1, 0}},
      {"LogicalOr", {Bool("[0, 0, 1, 1]"), Bool("[0, 1, 0, 1]")}, "", 'b', {0, 1, 1, 1}},
      {"LogicalAnd", {Bool("[0, 0, 1, 1]"), Bool("[0, 1, 0, 1]")}, "", 'b', {0, 0, 0, 1}},
      {"LogicalNot", {Bool("[0, 1]")}, "", 'b', {1, 0}},
      {"Any", {Bool("[0, 1, 0]")}, "", 'b', {1}},
      {"All", {Bool("[1, 0, 1]")}, "", 'b', {0}},
      {"Select", {Bool("[0, 1]"), F32("[1, 2]"), Any("3")}, "", 'f', {3, 2}},
      {"IEqual", {I32("[1, 2, 3]"), Any("2")}, "", 'b', {0, 1, 0}},
      {"INotEqual", {I32("[1, 2, 3]"), Any("2")}, "", 'b', {1, 0, 1}},
      {"UGreaterThan", {I32("[-1, 2, 1]"), Any("2")}, "", 'b', {1, 0, 0}},
      {"SGreaterThan", {I32("[-1, 2, 3]"), Any("2")}, "", 'b', {0, 0, 1}},
      {"UGreaterThanEqual", {I32("[-1, 2, 1]"), Any("2")}, "", 'b', {1, 1, 0}},
      {"SGreaterThanEqual", {I32("[-1, 2, 3]"), Any("2")}, "", 'b', {0, 1, 1}},
      {"ULessThan", {I32("[-1, 2, 1]"), Any("2")}, "", 'b', {0, 0, 1}},
      {"SLessThan", {I32("[-1, 2, 3]"), Any("2")}, "", 'b', {1, 0, 0}},
      {"ULessThanEqual", {I32("[-1, 2, 1]"), Any("2")}, "", 'b', {0, 1, 1}},
      {"SLessThanEqual", {I32("[-1, 2, 3]"), Any("2")}, "", 'b', {1, 1, 0}},
      {"FOrdEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {0, 1, 0, 0}},
      {"FUnordEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {0, 1, 0, 1}},
      {"FOrdNotEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {1, 0, 1, 0}},
      {"FUnordNotEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {1, 0, 1, 1}},
      {"FOrdLessThan", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {1, 0, 0, 0}},
      {"FUnordLessThan", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {1, 0, 0, 1}},
      {"FOrdGreaterThan", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {0, 0, 1, 0}},
      {"FUnordGreaterThan", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {0, 0, 1, 1}},
      {"FOrdLessThanEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {1, 1, 0, 0}},
      {"FUnordLessThanEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {1, 1, 0, 1}},
      {"FOrdGreaterThanEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {0, 1, 1, 0}},
      {"FUnordGreaterThanEqual", {Op("CompositeConstruct", F32("[1, 2, 3]") + ", " + kNanBits), Any("2")}, "", 'b', {0, 1, 1, 1}},

      // Conversions.
      {"ConvertFToU", {F32("[2.75, 4294967040]")}, "U32", 'u', {2, 4294967040}},
      {"ConvertFToS", {F32("[2.75, -2.75]")}, "I32", 'i', {2, -2}},
      {"ConvertSToF", {I32("-3")}, "F32", 'f', {-3}},
      {"ConvertUToF", {I32("-1")}, "F32", 'f', {4294967296}},
      {"ftoi", {Op("CompositeConstruct", F32("[-2.75, 1e10, -1e10]") + ", " + kNanBits)}, "", 'i', {-2, 2147483647, -2147483648, 0}, "Select"},
      {"ftou", {Op("CompositeConstruct", F32("[2.75, 1e10, -3]") + ", " + kNanBits)}, "", 'u', {2, 4294967295, 0, 0}, "Select"},
      {"UConvert", {I32("-1")}, "U16", 'u', {65535}},
      {"SConvert", {Typed("-2", "I16")}, "I32", 'i', {-2}},
      {"FConvert", {F32("[1.5, 65536]")}, "F16", 'd', {1.5, kInf}},
      {"QuantizeToF16", {F32("0.1")}, "", 'f', {0.0999755859375}},
      {"Bitcast", {F32("1")}, "U32", 'u', {1065353216}},
      {"GLSL.PackSnorm4x8", {F32("[1, -1, 0, 0.5]")}, "", 'u', {1073774975}},
      {"GLSL.PackUnorm4x8", {F32("[1, 0, 0.2, 9]")}, "", 'u', {4281532671}},
      {"GLSL.PackSnorm2x16", {F32("[1, -1]")}, "", 'u', {2147581951}},
      {"GLSL.PackUnorm2x16", {F32("[0, 1]")}, "", 'u', {4294901760}},
      {"GLSL.PackHalf2x16", {F32("[1, -2]")}, "", 'u', {3221240832}},
      {"GLSL.PackDouble2x32", {U32("[0, 1073217536]")}, "", 'd', {1.5}},
      {"GLSL.UnpackSnorm2x16", {U32("2147581951")}, "", 'f', {1, -1}},
      {"GLSL.UnpackUnorm2x16", {U32("4294901760")}, "", 'f', {0, 1}},
      {"GLSL.UnpackHalf2x16", {U32("3221240832")}, "", 'f', {1, -2}},
      {"GLSL.UnpackSnorm4x8", {U32("8487551")}, "", 'f', {1, -0.99212598, -1, 0}},
      {"GLSL.UnpackUnorm4x8", {U32("4281532671")}, "", 'f', {1, 0, 0.2, 1}},
      {"GLSL.UnpackDouble2x32", {F64("1.5")}, "", 'u', {0, 1073217536}},

      // Vectors. An index is an integer that isn't known when compiling.
      {"CompositeConstruct", {F32("[1, 2]"), F32("3")}, "", 'f', {1, 2, 3}},
      {"VectorExtractDynamic", {F32("[1, 2, 3]"), U32("2")}, "", 'f', {3}},
      {"VectorInsertDynamic", {F32("[1, 2, 3]"), Any("9"), Any("1")}, "", 'f', {1, 9, 3}},

      // Pixels next to this one.
      {"DPdx", {"{capture: color}"}},
      {"DPdy", {"{capture: color}"}},
      {"Fwidth", {"{capture: color}"}},
      {"DPdxFine", {"{capture: color}"}},
      {"DPdyFine", {"{capture: color}"}},
      {"FwidthFine", {"{capture: color}"}},
      {"DPdxCoarse", {"{capture: color}"}},
      {"DPdyCoarse", {"{capture: color}"}},
      {"FwidthCoarse", {"{capture: color}"}},
  };
  return cases;
}

std::string Join(const std::vector<std::string>& texts) {
  std::string joined;
  for (const std::string& text : texts) joined += (joined.empty() ? "" : ", ") + text;
  return joined;
}

/// @brief The module with types of all sizes.
Bytes Wide(spv_target_env version = SPV_ENV_VULKAN_1_1) {
  std::string module = Module(Color("OpStore %out %color\n"), "%half_t = OpTypeFloat 16\n%double = OpTypeFloat 64\n%short = OpTypeInt 16 1\n%ushort = OpTypeInt 16 0\n%long = OpTypeInt 64 1\n%ulong = OpTypeInt 64 0\n");
  for (const char* capability : {"Float16", "Float64", "Int16", "Int64"}) module = WithCapability(std::move(module), capability);
  return Assemble(module, version);
}

/// @brief A rule that multiplies the color with the first component of the value `made`.
std::string Uses(const std::string& emit, char result) {
  const std::string part = "{capture: made, components: x}";
  std::string factor = part;
  if (result == 'i') factor = Op("ConvertSToF", part, "F32");
  if (result == 'u') factor = Op("ConvertUToF", part, "F32");
  if (result == 'd') factor = Op("FConvert", part, "F32");
  if (result == 'b') factor = Op("Select", part + ", " + F32("1") + ", " + Any("0"));
  return Rule(kSum + "      emit:\n        - " + emit + "\n        - {op: FMul, operands: [{capture: sum}, " + factor + "], replace_captured: sum}\n");
}

std::string Named(const std::string& entry) { return "{name: made, " + entry.substr(1); }

/// @brief `used`: how many of these come after it, from Uses().
const Instruction* FindLast(const ShaderProgram& program, uint32_t opcode, size_t used = 0) {
  std::vector<const Instruction*> found;
  for (const Instruction& instruction : program.Instructions()) {
    if (instruction.opcode == opcode) found.push_back(&instruction);
  }
  return found.size() > used ? found[found.size() - 1 - used] : nullptr;
}

/// @brief The numbers that an instruction makes in a module.
std::vector<double> Numbers(const Bytes& module, uint32_t opcode, size_t used = 0) {
  std::vector<double> numbers;
  const auto program = ShaderProgram::FromBytes(module);
  const Instruction* instruction = FindLast(*program, opcode, used);
  if (instruction == nullptr) return numbers;
  try {
    Interpreter interpreter(*program, 1);
    interpreter.Run();
    Flatten(interpreter.ValueOf(instruction->id), numbers);
  } catch (const std::exception& error) {
    Check(false, error.what());
  }
  return numbers;
}

std::string Text(const std::vector<double>& numbers) {
  std::string text;
  for (const double number : numbers) text += std::format(" {}", number);
  return text;
}

/// @brief Integers have to be exact, and IsClose() takes infinity for close to anything.
bool IsSame(double a, double b) { return a == b || (std::isfinite(a) == std::isfinite(b) && IsClose(a, b) && std::abs(a - b) < 0.5); }
bool AreSame(const std::vector<double>& a, const std::vector<double>& b) {
  return std::ranges::equal(a, b, [](double x, double y) { return (std::isnan(x) && std::isnan(y)) || IsSame(x, y); });
}

void CheckMakes(const std::string& entry, char result, const std::vector<double>& expected, const std::string& made, const std::string& what) {
  const RecipeReport report = Apply(Uses(Named(entry), result), Wide(), what);
  if (!report.modified) return;
  const std::vector<double> numbers = Numbers(report.output_bytes, FindInstructionInfo(made)->opcode);
  Check(AreSame(numbers, expected), std::format("{} makes{}, not{}", what, Text(expected), Text(numbers)));
}

void TestCases() {
  for (const Case& test : Cases()) {
    const std::string made = test.made.empty() ? test.op : test.made;
    const std::string entry = Op(test.op, Join(test.operands), test.type);
    const bool constructs = test.op == "CompositeConstruct";  // It isn't an instruction until something uses the vector.
    const bool pair = test.op.ends_with("Extended") || test.op.ends_with("Struct") || test.op == "IAddCarry" || test.op == "ISubBorrow";
    Check(FindInstructionInfo(made)->Is(pair ? InstructionInfo::kPair : InstructionInfo::kPure), test.op + " can go when nothing uses it");
    for (const spv_target_env version : kVersions) {
      const RecipeReport report = Apply(Uses(Named(entry), test.result), Wide(version), test.op);
      if (!report.modified || constructs) continue;
      const auto program = ShaderProgram::FromBytes(report.output_bytes);
      const uint32_t opcode = FindInstructionInfo(made)->opcode;
      Check(FindLast(*program, opcode) != nullptr, test.op + " is in the module");
      if (!test.expected.empty()) {
        const std::vector<double> numbers = Numbers(report.output_bytes, opcode, test.op == "FMul" || test.op == "FConvert" ? 1 : 0);
        Check(AreSame(numbers, test.expected), std::format("{} makes{}, not{}", test.op, Text(test.expected), Text(numbers)));
      }
      // It can be matched, with all of its operands.
      std::string operands;
      for (size_t i = 0; i < test.operands.size(); ++i) operands += std::format("{}{{capture: operand{}}}", i == 0 ? "" : ", ", i);
      const auto matched = Run(Rule(std::format("      match: {{op: {}, capture: all, operands: [{}]}}\n", test.op, operands)), report.output_bytes);
      Check(matched && Matches(*matched) >= 1, test.op + " is matched");
    }
  }
}

bool CanEmit(const std::string& op) {
  const auto report = Run(Uses(Named(Op(op, F32("1"))), 'f'), Wide());
  return report || !report.error().contains(std::format("'{}' can't be emitted", op));
}

/// @brief What DXP can emit, this test and the table in the docs have the same instructions.
void TestCoverage(const std::filesystem::path& docs) {
  std::set<std::string> tested;
  for (const Case& test : Cases()) tested.insert(test.op);
  for (const InstructionInfo& info : dxp::spirv::GetInstructionInfos()) {
    const std::string name(info.name);
    // Reads of a resource aren't arithmetic, and have tests of their own.
    if (!info.Is(InstructionInfo::kPure) || name.starts_with("Image") || name == "ArrayLength") continue;
    if (CanEmit(name)) Check(tested.contains(name), name + " can be emitted, so it has a case");
  }
  std::set<std::string> documented;
  std::istringstream lines(ReadText(docs / "spirv_arithmetic.md"));
  for (std::string line; std::getline(lines, line);) {
    if (!line.starts_with("| ")) continue;
    // The third cell has the recipe: the names of its instructions.
    size_t begin = 0;
    for (int cell = 0; cell < 2 && begin != std::string::npos; ++cell) begin = line.find("| ", begin + 1);
    if (begin == std::string::npos) continue;
    std::string word;
    for (const char letter : line.substr(begin + 2, line.find(" |", begin + 1) - begin - 2) + " ") {
      if (std::isalnum(static_cast<unsigned char>(letter)) != 0 || letter == '.') {
        word += letter;
        continue;
      }
      if (FindInstructionInfo(word) != nullptr || std::ranges::contains(std::array{"saturate", "mad", "ftoi", "ftou", "udiv", "umod"}, word)) documented.insert(word);
      word.clear();
    }
  }
  for (const std::string& name : tested) Check(documented.contains(name), name + " is in the table of the docs");
  for (const std::string& name : documented) Check(tested.contains(name), name + " is in the table of the docs, so it can be emitted");
}

/// @brief The recipes that the docs give for D3D's meaning where one instruction isn't enough.
void TestMeaningOfD3d() {
  const auto clamped_field = [](const std::string& op, const std::string& value, const std::string& offset, const std::string& width) {
    const std::string at = Op("BitwiseAnd", offset + ", " + Any("31"));
    const std::string count = Op("GLSL.UMin", Op("BitwiseAnd", width + ", " + Any("31")) + ", " + Op("ISub", Any("32") + ", " + at));
    return Op(op, value + ", " + at + ", " + count);
  };
  CheckMakes(clamped_field("BitFieldUExtract", U32("4026531840"), U32("28"), U32("8")), 'u', {15}, "BitFieldUExtract", "ubfe over the end");
  CheckMakes(clamped_field("BitFieldUExtract", U32("4026531840"), U32("28"), U32("32")), 'u', {0}, "BitFieldUExtract", "ubfe of 32 bits");
  CheckMakes(clamped_field("BitFieldSExtract", I32("-268435456"), U32("28"), U32("8")), 'i', {-1}, "BitFieldSExtract", "ibfe over the end");
  CheckMakes(Op("ShiftLeftLogical", U32("3") + ", " + Op("BitwiseAnd", U32("33") + ", " + Any("31"))), 'u', {6}, "ShiftLeftLogical", "ishl by 33");
  const auto from_top = [](const std::string& op, const std::string& value) {
    const std::string bit = Op(op, value);
    return Op("Select", Op("IEqual", bit + ", " + Any("4294967295")) + ", " + bit + ", " + Op("ISub", Any("31") + ", " + bit));
  };
  CheckMakes(from_top("GLSL.FindUMsb", U32("[268435456, 0]")), 'u', {3, 4294967295}, "Select", "firstbit_hi");
  CheckMakes(Op("GLSL.PackHalf2x16", Op("CompositeConstruct", F32("1") + ", " + Any("0"))), 'u', {15360}, "GLSL.PackHalf2x16", "f32tof16");
  CheckMakes(Op("LogicalNot", Op("LogicalOr", Op("IsNan", kInfBits) + ", " + Op("IsInf", kInfBits))), 'b', {0}, "LogicalNot", "IsFinite");
  CheckMakes(Op("Select", Bool("[1, 0]") + ", " + I32("-1") + ", " + Any("0")), 'i', {-1, 0}, "Select", "a mask");
  const std::string magnitude = Op("BitwiseAnd", Op("Bitcast", F32("[1, 0, -1e38]"), "U32") + ", " + Any("2147483647"));
  CheckMakes(Op("ULessThan", Op("ISub", magnitude + ", " + Any("8388608")) + ", " + Any("2130706432")), 'b', {1, 0, 1}, "ULessThan", "IsNormal");
  CheckMakes(Op("ULessThan", Op("ISub", Op("BitwiseAnd", U32("2139095040") + ", " + Any("2147483647")) + ", " + Any("8388608")) + ", " + Any("2130706432")), 'b', {0}, "ULessThan", "IsNormal of infinity");
  // Constants get the type of the group.
  CheckMakes(Op("udiv", Any("7") + ", " + Any("0")), 'u', {4294967295}, "Select", "udiv of constants");
  CheckMakes(Op("ftoi", kInfBits), 'i', {2147483647}, "Select", "ftoi of infinity");
  // The interpreter's clamps are the same for NaN, a driver's only with this one.
  for (const std::string op : {"ftoi", "ftou"}) {
    const auto program = ShaderProgram::FromBytes(Apply(Uses(Named(Op(op, kNanBits)), op == "ftoi" ? 'i' : 'u'), Wide(), op + " of NaN").output_bytes);
    Check(program && FindLast(*program, FindInstructionInfo("GLSL.NClamp")->opcode) != nullptr, op + " clamps NaN to a number");
  }
  CheckMakes(Op("ftou", F32("4294967040")), 'u', {4294967040}, "Select", "ftou of the last float in range");
}

/// @brief On what the shader calculates, with vectors that are taken apart.
void TestPixels() {
  const Bytes module = Assemble(Module(Color("OpStore %out %color\n")));
  const auto check = [&](const std::string& emit, const std::string& what, const auto& change) {
    const RecipeReport report = Apply(Rule(kSum + "      emit:\n" + emit), module, what);
    if (report.modified) CheckPixels(module, report.output_bytes, what, [&](std::vector<double> pixel, const auto&) { change(pixel); return pixel; });
  };
  const auto length = [](const std::vector<double>& x) { return std::sqrt((x[0] * x[0]) + (x[1] * x[1]) + (x[2] * x[2])); };
  check(
      "        - {name: unit, op: GLSL.Normalize, operands: [{capture: sum, components: xyz}]}\n"
      "        - {name: size, op: GLSL.Length, operands: [{capture: sum, components: xyz}]}\n"
      "        - {op: CompositeConstruct, operands: [{capture: unit}, {capture: size}], replace_captured: sum}\n",
      "normalize and length", [&](std::vector<double>& x) {
        const double size = length(x);
        for (size_t i = 0; i < 3; ++i) x[i] /= size;
        x[3] = size;
      });
  check(
      "        - {name: parts, op: GLSL.FrexpStruct, operands: [{capture: sum, components: y}]}\n"
      "        - {name: whole, op: GLSL.ModfStruct, operands: [{capture: sum, components: x}]}\n"
      "        - {op: CompositeConstruct, operands: [{capture: whole}, {capture: parts}], replace_captured: sum}\n",
      "results of two numbers", [](std::vector<double>& x) {
        int exponent = 0;
        const double y = x[1];
        x[1] = std::trunc(x[0]);
        x[0] -= x[1];
        x[2] = std::frexp(y, &exponent);
        x[3] = exponent;
      });
  check(
      "        - {name: any, op: Any, operands: [{op: FOrdLessThan, operands: [{capture: sum}, {constant: -1.5}]}]}\n"
      "        - {op: Select, operands: [{capture: any}, {constant: 9}, {capture: sum}], replace_captured: sum}\n",
      "one bool for all", [](std::vector<double>& x) {
        if (std::ranges::any_of(x.begin(), x.begin() + 4, [](double number) { return number < -1.5; })) std::fill(x.begin(), x.begin() + 4, 9.0);
      });
}

/// @brief Both results of an instruction on vectors, as a compiler makes them.
void TestPairs() {
  const std::string body = R"(%input = OpLoad %vec4 %in
%bits = OpBitcast %uvec4 %input
%sum = OpUMulExtended %pair %bits %three
%low = OpCompositeExtract %uvec4 %sum 0
%high = OpCompositeExtract %uvec4 %sum 1
%mixed = OpIAdd %uvec4 %low %high
%color = OpConvertUToF %vec4 %mixed
OpStore %out %color
)";
  const Bytes module = Assemble(Module(body, "%uint = OpTypeInt 32 0\n%uvec4 = OpTypeVector %uint 4\n%pair = OpTypeStruct %uvec4 %uvec4\n%u3 = OpConstant %uint 3\n%three = OpConstantComposite %uvec4 %u3 %u3 %u3 %u3\n"));
  CheckValid(module, "a pair of vectors");
  const std::string pattern = "{op: UMulExtended, operands: [{constant: 3}, {op: Bitcast, capture: bits}]}";
  Apply(Rule("      match: " + pattern + "\n"), module, "a pair of vectors is matched");
  Apply(Rule("      match: {op: UMulExtended, operands: [{constant: 4}]}\n"), module, "a pair of vectors with another constant", 0);
  const RecipeReport report = Apply(Rule("      match: {op: IAdd, capture: mixed, operands: [" + pattern + ", {op: UMulExtended}]}\n      emit:\n        - {op: IMul, operands: [{capture: bits}, {constant: 3}], replace_captured: mixed}\n"), module, "the results of a pair are matched");
  Check(report.modified && FindLast(*ShaderProgram::FromBytes(report.output_bytes), 151) == nullptr, "the pair goes when nothing uses it");
  CheckError(Rule("      match: {op: UMulExtended, capture: pair}\n      emit:\n        - {constant: 1, type: U32, replace_captured: pair}\n"), module, "can't replace 'pair': the new value has another type");
}

void TestCapabilities() {
  const auto emit = [](const std::string& entry, char result) { return Uses(Named(entry), result); };
  const std::string color = "{capture: color}";
  using Names = std::vector<std::string>;
  for (const std::string op : {"DPdx", "DPdy", "Fwidth"}) {
    Check(Apply(emit(Op(op, color), 'f'), Wide(), op).added_capabilities.empty(), op + " needs no capability");
    for (const std::string kind : {"Fine", "Coarse"}) Check(Apply(emit(Op(op + kind, color), 'f'), Wide(), op + kind).added_capabilities == Names{"DerivativeControl"}, op + kind + " needs a capability");
  }
  const std::string dot = emit(Op("UDot", U32("1") + ", " + Any("2")), 'u');
  for (const spv_target_env version : kVersions) {
    const RecipeReport report = Apply(dot, Wide(version), "UDot");
    Check(report.added_capabilities == Names{"DotProduct", "DotProductInput4x8BitPacked"}, "UDot needs two capabilities");
    Check(report.added_extensions == (version == SPV_ENV_UNIVERSAL_1_0 ? Names{"SPV_KHR_integer_dot_product"} : Names{}), "UDot is an extension before SPIR-V 1.6");
  }
}

void TestErrors() {
  const Bytes module = Wide();
  const auto fails = [&](const std::string& entry, const std::string& message, char result = 'f') { CheckError(Uses(Named(entry), result), module, message); };
  fails(Op("Any", Bool("1")), "can't emit 'Any': its operands have one component, not a vector's", 'b');
  fails(Op("GLSL.Cross", F32("[1, 2]") + ", " + Any("1")), "can't emit 'GLSL.Cross': its operands have 2 components, not 3");
  fails(Op("GLSL.PackHalf2x16", F32("1")), "can't emit 'GLSL.PackHalf2x16': its operands have 1 components, not 2", 'u');
  fails(Op("GLSL.Refract", F32("[1, 2]") + ", " + F32("[1, 2]") + ", " + Any("[1, 2]")), "can't emit 'GLSL.Refract': operand 2 has 2 components, not one");
  fails(Op("BitFieldUExtract", U32("1") + ", " + U32("[1, 2]") + ", " + Any("1")), "can't emit 'BitFieldUExtract': operand 1 has 2 components, not one", 'u');
  fails(Op("BitFieldUExtract", U32("1") + ", " + F32("1") + ", " + Any("1")), "can't emit 'BitFieldUExtract': operand 1 has the wrong type", 'u');
  fails(Op("GLSL.Refract", Any("[1, 2]") + ", " + Any("[1, 2]") + ", " + I32("1")), "can't emit 'GLSL.Refract': operand 0 has the wrong type");
  fails(Op("IAddCarry", U32("[1, 2]") + ", " + Any("1")), "can't emit 'IAddCarry': it has two results, so its operands have one component", 'u');
  fails(Op("IAddCarry", I32("1") + ", " + Any("1")), "can't emit 'IAddCarry': operand 0 has the wrong type", 'u');
  fails(Op("DPdx", F64("1")), "can't emit 'DPdx': it only works with 32 bit numbers");
  fails(Op("BitCount", Typed("1", "U64")), "can't emit 'BitCount': it only works with 32 bit numbers", 'u');
  fails(Op("GLSL.Asinh", F64("1")), "can't emit 'GLSL.Asinh': it doesn't work with 64 bit numbers");
  fails(Op("SConvert", U32("1"), "I32"), "can't emit 'SConvert': its type has the same size", 'i');
  fails(Op("UConvert", U32("1"), "I16"), "can't emit 'UConvert': its type doesn't fit", 'u');
  fails(Op("UConvert", U32("1")), "'UConvert' needs a type", 'u');
  fails(Op("GLSL.PackHalf2x16", F32("[1, 2]"), "U32"), "'GLSL.PackHalf2x16' has the type of its operands", 'u');
  fails(Op("udiv", I32("1") + ", " + Any("1")), "can't emit 'udiv': operand 0 has the wrong type", 'u');
  fails(Op("udiv", U32("1")), "'udiv' has 2 operands, not 1", 'u');
  fails(Op("GroupNonUniformAll", Bool("1")), "'GroupNonUniformAll' can't be emitted", 'b');

  const Bytes narrow = Assemble(Module(Color("OpStore %out %color\n")));
  CheckError(Uses(Named(Op("FConvert", F32("1"), "F16")), 'd'), narrow, "can't emit 'FConvert': the module doesn't have the type");
  CheckError(Uses(Named(Op("GLSL.PackDouble2x32", U32("[1, 2]"))), 'd'), narrow, "can't emit 'GLSL.PackDouble2x32': the module doesn't have the type");

  const std::string vertex = Replaced(Replaced(Module(Color("OpStore %out %color\n")), "Fragment", "Vertex"), "OpExecutionMode %main OriginUpperLeft\n", "");
  CheckError(Uses(Named(Op("DPdx", "{capture: color}")), 'f'), Assemble(vertex), "can't emit 'DPdx': only a pixel shader has derivatives");
}

/// @brief In modules of the compilers, on the color that they clamp.
void TestCompilers(const std::filesystem::path& folder) {
  const std::string rule = Rule(
      "      match: {op: saturate, capture: clamped, operands: [{capture: color}], feeds: {output: 0, components: x}}\n      emit:\n"
      "        - {name: packed, op: GLSL.PackHalf2x16, operands: [{op: CompositeConstruct, operands: [{capture: clamped, components: x}, {op: DPdxFine, operands: [{capture: clamped, components: x}]}]}]}\n"
      "        - {op: GLSL.UnpackHalf2x16, operands: [{capture: packed}], components: x, replace_captured: clamped}\n",
      "first");
  for (const std::string name : {"dxc_1", "glslang_1", "dxvk2_1", "dxvk3_1"}) {
    const Bytes module = Assemble(ReadText(folder / (name + ".spvasm")), name == "dxvk3_1" ? SPV_ENV_UNIVERSAL_1_6 : SPV_ENV_UNIVERSAL_1_3);
    CheckValid(module, name);
    const RecipeReport report = Apply(rule, module, name);
    Check(report.modified, name + " changes");
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: spirv_arithmetic_test <folder of the test modules>\n";
    return 1;
  }
  const std::filesystem::path folder(argv[1]);
  TestCases();
  TestCoverage(folder / "../../../docs");
  TestMeaningOfD3d();
  TestPixels();
  TestPairs();
  TestCapabilities();
  TestErrors();
  TestCompilers(folder);
  if (failures == 0) std::cout << "spirv_arithmetic_test passed\n";
  return failures == 0 ? 0 : 1;
}
