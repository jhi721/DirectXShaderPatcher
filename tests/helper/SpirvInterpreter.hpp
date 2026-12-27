#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <spirv/unified1/GLSL.std.450.h>
#include <spirv/unified1/spirv.h>

#include "src/dxp/spirv/InstructionInfo.hpp"
#include "src/dxp/spirv/ShaderProgram.hpp"

// Runs a pixel shader for one pixel, so a test can compare what two modules draw. It knows what the test modules use, and
// throws at anything else. Uniforms and textures have made up values, the same for the same access.
namespace spirv_test {

struct Value {
  std::vector<Value> parts;  ///< Empty for a number.
  double number = 0.0;
  uint32_t variable = 0;       ///< Of a pointer.
  std::vector<uint32_t> path;  ///< Of a pointer.
};

class Interpreter {
 public:
  /// @brief `clamps` false: a clamp to 0..1 passes its value through, which is what a removed one has to look like.
  Interpreter(const dxp::spirv::ShaderProgram& program, uint32_t seed, bool clamps = true)
      : program_(program), code_(program.Instructions()), seed_(seed), clamps_(clamps) {}

  /// @brief The outputs by variable id. None when the shader discards the pixel.
  std::map<uint32_t, Value> Run() {
    uint32_t entry = 0;
    for (uint32_t i = 0; i < code_.size(); ++i) {
      const auto& it = code_[i];
      if (it.opcode == SpvOpEntryPoint) entry = it.operands[1];
      if (it.opcode == SpvOpFunction) functions_[it.id] = i;
      if (it.opcode == SpvOpLabel) labels_[it.id] = i;
      if (functions_.empty()) Declare(it);
    }
    try {
      Call(entry, {});
    } catch (const Killed&) {
      return {};
    }
    std::map<uint32_t, Value> outputs;
    for (const auto& it : code_) {
      if (it.opcode == SpvOpVariable && it.operands[0] == SpvStorageClassOutput) outputs[it.id] = memory_[it.id];
    }
    return outputs;
  }

 private:
  using Instruction = dxp::spirv::Instruction;
  struct Killed {};

  [[noreturn]] static void Fail(const std::string& what) { throw std::runtime_error("interpreter: " + what); }

  const Instruction& TypeOf(uint32_t type) const { return code_[program_.FindDefinition(type)]; }

  /// @brief A value of a type. `made_up` numbers differ by path and seed, else they're 0.
  Value Make(uint32_t type_id, bool made_up, uint32_t hash) const {
    const Instruction& type = TypeOf(type_id);
    Value value;
    const auto add = [&](uint32_t part, uint32_t count) {
      for (uint32_t i = 0; i < count; ++i) value.parts.push_back(Make(part, made_up, (hash * 31) + i + 1));
    };
    switch (type.opcode) {
      case SpvOpTypeVector:
      case SpvOpTypeMatrix:
        add(type.operands[0], type.operands[1]);
        break;
      case SpvOpTypeArray:
        add(type.operands[0], static_cast<uint32_t>(*program_.ConstantValue({type.operands[1]})));
        break;
      case SpvOpTypeStruct:
        for (uint32_t i = 0; i < type.operands.size(); ++i) value.parts.push_back(Make(type.operands[i], made_up, (hash * 31) + i + 1));
        break;
      default:
        if (made_up) {
          const uint32_t mixed = (hash ^ (seed_ * 0x9E3779B9U)) * 0x85EBCA6BU;
          value.number = type.opcode == SpvOpTypeFloat ? static_cast<float>(((mixed >> 8) % 4000) / 1000.0 - 1.0) : (mixed >> 8) % (type.opcode == SpvOpTypeBool ? 2 : 7);
        }
        break;
    }
    return value;
  }

  void Declare(const Instruction& it) {
    if (it.opcode == SpvOpVariable) {
      const uint32_t storage = it.operands[0];
      const uint32_t type = TypeOf(it.type).operands[1];
      values_[it.id] = {.variable = it.id};
      if (storage == SpvStorageClassInput) memory_[it.id] = Make(type, true, 17 + program_.FindDecoration(it.id, SpvDecorationBuiltIn).value_or(0));
      if (storage == SpvStorageClassOutput || storage == SpvStorageClassPrivate) memory_[it.id] = it.operands.size() > 1 ? values_.at(it.operands[1]) : Make(type, false, 0);
    } else if (it.opcode == SpvOpConstantComposite) {
      for (const uint32_t part : it.operands) values_[it.id].parts.push_back(values_.at(part));
    } else if (it.opcode == SpvOpConstantNull) {
      values_[it.id] = Make(it.type, false, 0);
    } else if (it.opcode == SpvOpSpecConstant) {
      values_[it.id].number = it.operands[0];
    } else if (it.opcode >= SpvOpConstantTrue && it.opcode <= SpvOpConstant) {
      values_[it.id].number = *program_.ConstantValue({it.id});
    }
  }

  Value& At(const Value& pointer) {
    Value* value = &memory_.at(pointer.variable);
    for (const uint32_t index : pointer.path) value = &value->parts.at(index);
    return *value;
  }

  Value Load(const Instruction& it) {
    const Value& pointer = values_.at(it.operands[0]);
    if (memory_.contains(pointer.variable)) return At(pointer);
    // Not of the variable's id, which can change.
    uint32_t hash = 7 + (program_.FindDecoration(pointer.variable, SpvDecorationDescriptorSet).value_or(0) * 1000) + program_.FindDecoration(pointer.variable, SpvDecorationBinding).value_or(0);
    for (const uint32_t index : pointer.path) hash = (hash * 131) + index + 1;
    const uint32_t opcode = TypeOf(it.type).opcode;
    if (opcode == SpvOpTypeImage || opcode == SpvOpTypeSampler || opcode == SpvOpTypeSampledImage) return {.number = static_cast<double>(hash)};
    return Make(it.type, true, hash);
  }

  double Calculate(const Instruction& it, std::span<const double> x) const {
    using dxp::spirv::kGlsl;
    switch (it.opcode) {
      case SpvOpFAdd:
      case SpvOpIAdd:
        return x[0] + x[1];
      case SpvOpFSub:
      case SpvOpISub:
        return x[0] - x[1];
      case SpvOpFMul:
      case SpvOpIMul:
      case SpvOpVectorTimesScalar:
        return x[0] * x[1];
      case SpvOpFDiv:
        return x[0] / x[1];
      case SpvOpFNegate:
        return -x[0];
      case SpvOpFOrdGreaterThan:
        return x[0] > x[1];
      case SpvOpFOrdLessThan:
      case SpvOpSLessThan:
        return x[0] < x[1];
      case SpvOpFOrdLessThanEqual:
        return x[0] <= x[1];
      case SpvOpFOrdGreaterThanEqual:
        return x[0] >= x[1];
      case SpvOpULessThanEqual:
        return x[0] <= x[1];
      case SpvOpFOrdEqual:
        return x[0] == x[1];
      case SpvOpFUnordNotEqual:
      case SpvOpINotEqual:
        return x[0] != x[1];
      case SpvOpIEqual:
        return x[0] == x[1];
      case SpvOpLogicalNot:
        return x[0] == 0.0;
      case SpvOpSelect:
        return x[0] != 0.0 ? x[1] : x[2];
      case SpvOpConvertFToU:
      case SpvOpConvertFToS:
        return std::trunc(x[0]);
      case SpvOpConvertUToF:
      case SpvOpConvertSToF:
      case SpvOpUConvert:
      case SpvOpFConvert:
        return x[0];
      case SpvOpBitcast:
        return static_cast<double>(std::bit_cast<uint32_t>(static_cast<float>(x[0])));
      case SpvOpShiftLeftLogical:
        return static_cast<uint32_t>(x[0]) << (static_cast<uint32_t>(x[1]) & 31U);
      case SpvOpShiftRightLogical:
        return static_cast<uint32_t>(x[0]) >> (static_cast<uint32_t>(x[1]) & 31U);
      case SpvOpBitwiseOr:
        return static_cast<uint32_t>(x[0]) | static_cast<uint32_t>(x[1]);
      case SpvOpBitFieldUExtract:
        return (static_cast<uint32_t>(x[0]) >> static_cast<uint32_t>(x[1])) & ((1U << static_cast<uint32_t>(x[2])) - 1U);
      case kGlsl | GLSLstd450RoundEven:
        return std::nearbyint(x[0]);
      case kGlsl | GLSLstd450Pow:
        return std::pow(x[0], x[1]);
      case kGlsl | GLSLstd450Exp2:
        return std::exp2(x[0]);
      case kGlsl | GLSLstd450Log2:
        return std::log2(x[0]);
      case kGlsl | GLSLstd450FAbs:
        return std::abs(x[0]);
      case kGlsl | GLSLstd450Fma:
        return static_cast<float>(x[0] * x[1]) + x[2];
      case kGlsl | GLSLstd450FMin:
      case kGlsl | GLSLstd450NMin:
        return !clamps_ && x[1] == 1.0 ? x[0] : std::fmin(x[0], x[1]);
      case kGlsl | GLSLstd450FMax:
      case kGlsl | GLSLstd450NMax:
        return !clamps_ && x[1] == 0.0 ? x[0] : std::fmax(x[0], x[1]);
      case kGlsl | GLSLstd450FClamp:
      case kGlsl | GLSLstd450NClamp:
        return !clamps_ && x[1] == 0.0 && x[2] == 1.0 ? x[0] : std::fmin(std::fmax(x[0], x[1]), x[2]);
      case kGlsl | GLSLstd450FMix:
        return x[0] + ((x[1] - x[0]) * x[2]);
      default:
        Fail("instruction " + std::to_string(it.opcode));
    }
  }

  Value Each(const Instruction& it) {
    const auto shape = program_.ShapeOf(it.type);
    const bool is_float = TypeOf(shape->scalar).opcode == SpvOpTypeFloat;
    Value result;
    for (uint32_t i = 0; i < shape->count; ++i) {
      std::vector<double> x;
      for (const uint32_t id : it.operands) {
        const Value& operand = values_.at(id);
        x.push_back(operand.parts.empty() ? operand.number : operand.parts.at(i).number);
      }
      const double number = Calculate(it, x);
      Value part{.number = is_float ? static_cast<double>(static_cast<float>(number)) : number};
      if (shape->count == 1) return part;
      result.parts.push_back(std::move(part));
    }
    return result;
  }

  Value Evaluate(const Instruction& it) {
    const auto value = [&](size_t operand) -> const Value& { return values_.at(it.operands[operand]); };
    const dxp::spirv::InstructionInfo* info = dxp::spirv::FindInstructionInfo(it.opcode);
    if (info != nullptr && info->Is(dxp::spirv::InstructionInfo::kEach)) return Each(it);
    switch (it.opcode) {
      case SpvOpLoad:
        return Load(it);
      case SpvOpCopyObject:
        return value(0);
      case SpvOpAccessChain:
      case SpvOpInBoundsAccessChain: {
        Value pointer = value(0);
        for (size_t i = 1; i < it.operands.size(); ++i) pointer.path.push_back(static_cast<uint32_t>(value(i).number));
        return pointer;
      }
      case SpvOpCompositeConstruct: {
        Value result;
        const bool vector = program_.ShapeOf(it.type).has_value();
        for (size_t i = 0; i < it.operands.size(); ++i) {
          if (vector && !value(i).parts.empty()) {
            result.parts.insert(result.parts.end(), value(i).parts.begin(), value(i).parts.end());
          } else {
            result.parts.push_back(value(i));
          }
        }
        return result;
      }
      case SpvOpCompositeExtract: {
        Value result = value(0);
        for (const uint32_t index : it.operands.subspan(1)) {
          Value part = result.parts.at(index);
          result = std::move(part);
        }
        return result;
      }
      case SpvOpCompositeInsert: {
        Value result = value(1);
        Value* part = &result;
        for (const uint32_t index : it.operands.subspan(2)) part = &part->parts.at(index);
        *part = value(0);
        return result;
      }
      case SpvOpVectorShuffle: {
        std::vector<Value> all = value(0).parts;
        all.insert(all.end(), value(1).parts.begin(), value(1).parts.end());
        Value result;
        for (const uint32_t index : it.operands.subspan(2)) result.parts.push_back(all.at(index));
        return result;
      }
      case SpvOpDot: {
        Value result;
        for (size_t i = 0; i < value(0).parts.size(); ++i) {
          result.number = static_cast<float>(result.number + static_cast<float>(value(0).parts[i].number * value(1).parts[i].number));
        }
        return result;
      }
      case SpvOpSampledImage:
        return {.number = (value(0).number * 7) + value(1).number};
      case SpvOpImage:
        return value(0);
      case SpvOpImageQuerySizeLod:
        return {.parts = {{.number = 64.0}, {.number = 64.0}}};
      case SpvOpImageFetch:
      case SpvOpImageGather:
      case SpvOpImageSampleDrefImplicitLod:
      case SpvOpImageSampleImplicitLod:
      case SpvOpImageSampleExplicitLod:     {
        uint32_t hash = 5 + static_cast<uint32_t>(value(0).number);
        if (it.operands.size() > 3 && it.opcode != SpvOpImageGather && it.operands[2] == SpvImageOperandsLodMask) hash += static_cast<uint32_t>(value(3).number * 100) + 1;
        for (const Value& part : value(1).parts) hash = (hash * 131) + std::bit_cast<uint32_t>(static_cast<float>(part.number));
        return Make(it.type, true, hash);
      }
      default:
        Fail("instruction " + std::to_string(it.opcode));
    }
  }

  Value Call(uint32_t function, const std::vector<Value>& arguments) {
    uint32_t block = 0;
    uint32_t from = 0;
    size_t argument = 0;
    for (uint32_t i = functions_.at(function) + 1;;) {
      if (++steps_ > 100'000) Fail("no end");
      const auto& it = code_[i];
      const auto go_to = [&](uint32_t label) {
        from = std::exchange(block, label);
        i = labels_.at(label) + 1;
      };
      switch (it.opcode) {
        case SpvOpFunctionParameter:
          values_[it.id] = arguments.at(argument++);
          break;
        case SpvOpLabel:
          block = it.id;
          break;
        case SpvOpNop:
        case SpvOpLine:
        case SpvOpNoLine:
        case SpvOpLoopMerge:
        case SpvOpSelectionMerge:
          break;
        case SpvOpPhi: {
          // All of a block get their values at once.
          std::map<uint32_t, Value> phis;
          for (; code_[i].opcode == SpvOpPhi; ++i) {
            const auto operands = code_[i].operands;
            for (size_t k = 0; k + 1 < operands.size(); k += 2) {
              if (operands[k + 1] == from) phis[code_[i].id] = values_.at(operands[k]);
            }
          }
          for (auto& [id, value] : phis) values_[id] = std::move(value);
          continue;
        }
        case SpvOpVariable:
          values_[it.id] = {.variable = it.id};
          memory_[it.id] = it.operands.size() > 1 ? values_.at(it.operands[1]) : Make(TypeOf(it.type).operands[1], false, 0);
          break;
        case SpvOpStore:
          At(values_.at(it.operands[0])) = values_.at(it.operands[1]);
          break;
        case SpvOpBranch:
          go_to(it.operands[0]);
          continue;
        case SpvOpBranchConditional:
          go_to(it.operands[values_.at(it.operands[0]).number != 0.0 ? 1 : 2]);
          continue;
        case SpvOpSwitch: {
          uint32_t target = it.operands[1];
          for (size_t k = 2; k + 1 < it.operands.size(); k += 2) {
            if (it.operands[k] == values_.at(it.operands[0]).number) target = it.operands[k + 1];
          }
          go_to(target);
          continue;
        }
        case SpvOpDemoteToHelperInvocation:
          break;
        case SpvOpKill:
          throw Killed();
        case SpvOpReturn:
          return {};
        case SpvOpReturnValue:
          return values_.at(it.operands[0]);
        case SpvOpFunctionCall: {
          std::vector<Value> passed;
          for (const uint32_t id : it.operands.subspan(1)) passed.push_back(values_.at(id));
          values_[it.id] = Call(it.operands[0], passed);
          break;
        }
        default:
          values_[it.id] = Evaluate(it);
          break;
      }
      ++i;
    }
  }

  const dxp::spirv::ShaderProgram& program_;
  std::span<const Instruction> code_;
  uint32_t seed_;
  bool clamps_;
  uint32_t steps_ = 0;
  std::map<uint32_t, uint32_t> functions_;
  std::map<uint32_t, uint32_t> labels_;
  std::map<uint32_t, Value> values_;
  std::map<uint32_t, Value> memory_;
};

}  // namespace spirv_test
