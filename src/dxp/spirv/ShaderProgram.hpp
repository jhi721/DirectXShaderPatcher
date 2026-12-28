#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "dxp/ExportTypes.hpp"
#include "dxp/StepResults.hpp"

namespace dxp::spirv {

/// @brief "No instruction", "no block".
inline constexpr uint32_t kNone = std::numeric_limits<uint32_t>::max();

/// @brief One number inside a value: the result id, and the indices down to the number. The path is empty for a scalar,
/// and for a value that isn't made of numbers (an image).
struct Component {
  uint32_t id = 0;
  std::vector<uint32_t> path;
  /// @brief The calls the value is in, from the entry point's on, as each has values of its own. Empty in an entry point,
  /// for constants, and for what a function calculates in any call.
  std::vector<uint32_t> calls;

  auto operator<=>(const Component&) const = default;
};

struct Instruction {
  uint32_t opcode = 0;                 ///< spv::Op, or kGlsl + the number of a GLSL.std.450 function.
  uint32_t type = 0;                   ///< Result type id, 0 without a result.
  uint32_t id = 0;                     ///< Result id, 0 without a result.
  std::span<const uint32_t> operands;  ///< The words after those (and after a GLSL function's number).
  uint32_t owner = 0;                  ///< Set for a while on inserted instructions, see ShaderProgram::Insert.
};

/// @brief A scalar or a vector of 2 to 4 of them.
struct Shape {
  uint32_t scalar = 0;  ///< The scalar type's id.
  uint32_t count = 1;
};

/// @brief A value that comes from other places of the program, which can depend on the way it took.
struct Merge {
  enum class Kind : std::uint8_t {
    Phi,        ///< Instructions: the labels it names.
    Variable,   ///< The stores that can be the last one before the load.
    Return,     ///< The returns of the called function.
    Parameter,  ///< The call that passes it.
  };
  Kind kind = Kind::Phi;
  std::vector<Component> sources;      ///< One per way, not traced further.
  std::vector<uint32_t> instructions;  ///< One for each source.
};

/// @brief A store to a variable or to a part of it.
struct VariableStoreInfo {
  uint32_t instruction = 0;
  std::vector<uint32_t> path;  ///< Which part of the variable.
};

/// @brief What a value is read from, or what a pointer points to: a variable, and the place in it.
struct VariablePart {
  uint32_t variable = 0;
  std::vector<uint32_t> path;    ///< To what the pointer points to, up to the first index that isn't constant.
  bool exact = true;             ///< False when there is such an index.
  uint32_t type = 0;             ///< What the pointer points to.
  std::vector<uint32_t> inside;  ///< The rest of the way to the value, after the load.
  bool loaded = false;           ///< False for a pointer.
};

/// @brief What a value is read from: a descriptor, and for a buffer the place in it.
struct ResourceRead {
  uint32_t variable = 0;
  uint32_t set = 0;
  uint32_t binding = 0;
  std::optional<uint32_t> offset;  ///< In bytes. Unset for an image or a sampler, and when it isn't constant.
};

/// @brief An instruction that isn't in the module yet.
struct Insertion {
  /// @brief The order a module needs, for what goes to the same place.
  enum class Section : std::uint8_t {
    Capability,
    Extension,
    Other,
    Function,
  };
  uint32_t before = 0;
  Instruction instruction;
  Section section = Section::Other;
};

/// @brief Whether the instruction ends a block.
bool IsTerminator(uint32_t opcode);

/// @brief A SPIR-V module, read as a graph of values and changed in place.
///
/// Instructions are addressed by their index in Instructions(). Changes are collected and made by Commit(), which
/// renumbers the instructions; until then every query answers for the module before the changes. Loading rejects modules
/// that are cut short or have ids, blocks or branches that can't be, so queries never leave the module. It doesn't
/// replace spirv-val.
class ShaderProgram {
 public:
  ShaderProgram() = default;
  // The instructions point into the pool, so a copy would point into the original's.
  ShaderProgram(const ShaderProgram&) = delete;
  ShaderProgram& operator=(const ShaderProgram&) = delete;
  ShaderProgram(ShaderProgram&&) = default;
  ShaderProgram& operator=(ShaderProgram&&) = default;
  ~ShaderProgram() = default;

  static std::expected<ShaderProgram, std::string> FromBytes(std::span<const uint8_t> bytes);
  [[nodiscard]] std::vector<uint8_t> Serialize() const;

  [[nodiscard]] uint32_t MajorVersion() const { return (header_[1] >> 16) & 0xFF; }
  [[nodiscard]] uint32_t MinorVersion() const { return (header_[1] >> 8) & 0xFF; }
  [[nodiscard]] std::span<const Instruction> Instructions() const { return instructions_; }

  [[nodiscard]] uint32_t FirstFunction() const { return first_function_; }

  /// @brief Whether the module declares the capability, or one that brings it along.
  [[nodiscard]] bool HasCapability(uint32_t capability) const;
  [[nodiscard]] bool HasExtension(std::string_view extension) const { return extensions_.contains(extension); }

  // ── Values ────────────────────────────────────────────────────────────────

  /// @brief Index of the instruction that makes the id, or kNone.
  [[nodiscard]] uint32_t FindDefinition(uint32_t id) const { return id < definitions_.size() ? definitions_[id] : kNone; }
  /// @brief Type id of a value, 0 when it has none.
  [[nodiscard]] uint32_t TypeOf(uint32_t id) const;
  /// @brief nullopt for a type that is neither a scalar nor a vector.
  [[nodiscard]] std::optional<Shape> ShapeOf(uint32_t type) const;
  /// @brief I1, I8..I64, U8..U64, F16..F64, or Invalid.
  [[nodiscard]] ComponentType ScalarType(uint32_t type) const;
  /// @brief The type of a part of a value of this type, 0 when there is no such part.
  [[nodiscard]] uint32_t TypeAt(uint32_t type, std::span<const uint32_t> path) const;
  /// @brief The component an operand gives to component `index` of a component-wise result.
  [[nodiscard]] Component ComponentOf(uint32_t id, uint32_t index) const;
  [[nodiscard]] std::vector<Component> ComponentsOf(uint32_t id) const;
  /// @brief Of a member of a structure. Empty when it isn't a number or a vector.
  [[nodiscard]] std::vector<Component> ComponentsOf(uint32_t id, uint32_t member) const;
  /// @brief The value of a constant. nullopt for anything else, specialization constants included.
  [[nodiscard]] std::optional<double> ConstantValue(const Component& component) const;
  /// @brief Follows a component to the instruction that calculates it: through copies, vectors taken apart and put
  /// together, and variables when only one store can reach the load. Also from a call to what the function returns, and
  /// from a parameter to what the call in `calls` passes. `passed` gets the values before each of these steps.
  [[nodiscard]] Component Trace(Component component, std::vector<Component>* passed = nullptr) const;
  /// @brief As Trace, but it stays in the function.
  [[nodiscard]] Component TraceInFunction(Component component) const;
  /// @brief The sources of a component from TraceInFunction that is a merge. nullopt for others, and when a source isn't
  /// known.
  [[nodiscard]] std::optional<Merge> FindMerge(const Component& component) const;
  /// @brief The variable that a traced value is loaded from, or that it points to. An image and sampler in one is read from
  /// where the image is. nullopt for other values.
  [[nodiscard]] std::optional<VariablePart> FindVariable(const Component& component) const;
  /// @brief The descriptor that a traced image, sampler or number of a buffer is loaded from, or that a pointer points to.
  /// nullopt for other values.
  [[nodiscard]] std::optional<ResourceRead> FindResource(const Component& component) const;
  /// @brief The type that a descriptor's variable has behind its pointer and arrays, nullptr when it isn't known.
  [[nodiscard]] const Instruction* FindDescriptorType(const Instruction& variable) const;
  /// @brief The first OpName of an id, empty without one.
  [[nodiscard]] std::string FindName(uint32_t id) const;
  /// @brief The operand of a decoration. `member` for one of a structure's member.
  [[nodiscard]] std::optional<uint32_t> FindDecoration(uint32_t id, uint32_t decoration, uint32_t member = kNone) const;
  [[nodiscard]] bool IsPixelShader() const;
  /// @brief The reachable stores to a variable whose place in it is constant.
  [[nodiscard]] std::vector<VariableStoreInfo> StoresTo(uint32_t variable) const;
  /// @brief Whether one number of a variable has a value at the instruction, on every way to it. Where it isn't known what is
  /// written, it is.
  [[nodiscard]] bool IsWritten(const VariablePart& number, uint32_t instruction) const;
  /// @brief The same at every end of the shader. An invocation that is killed or demoted has none.
  [[nodiscard]] bool IsWrittenAtEnd(const VariablePart& number) const;

  // ── Control flow ──────────────────────────────────────────────────────────

  [[nodiscard]] bool IsReachable(uint32_t instruction) const;
  /// @brief Whether the instruction can use the id (its definition dominates it).
  [[nodiscard]] bool IsAvailable(uint32_t id, uint32_t instruction) const;
  /// @brief Where to insert what has to be calculated before the instruction's block ends.
  [[nodiscard]] uint32_t BlockEnd(uint32_t instruction) const;
  /// @brief Where a variable of the instruction's function is declared.
  [[nodiscard]] uint32_t VariablesBegin(uint32_t instruction) const;
  /// @brief The first place after the result of an instruction or a parameter is known, and after the phis and variables that
  /// begin its block.
  [[nodiscard]] uint32_t PlaceAfter(uint32_t instruction) const;
  /// @brief The ways to call the function the instruction is in, as Component::calls. One empty way for an entry point.
  /// None when nothing calls it, and when there are too many.
  [[nodiscard]] std::vector<std::vector<uint32_t>> CallsTo(uint32_t instruction) const;

  // ── Changes ───────────────────────────────────────────────────────────────

  /// @brief Declares a capability. False when the module has it already.
  bool AddCapability(uint32_t capability);
  /// @brief What it takes to calculate with numbers of a type, for 8 and 16 bit ones. A module can have them without that,
  /// when it only loads, stores and converts them. Insert() and so on do it for the type of a result.
  void AddCapabilityOf(uint32_t type);
  /// @brief Declares an extension of SPIR-V. False when the module has it already. The caller knows from which version on
  /// what it needs is a part of SPIR-V.
  bool AddExtension(std::string_view extension);
  /// @brief What AddCapability() and AddExtension() have declared, in all commits.
  [[nodiscard]] const std::vector<uint32_t>& AddedCapabilities() const { return added_capabilities_; }
  [[nodiscard]] const std::vector<std::string>& AddedExtensions() const { return added_extensions_; }
  /// @brief The module's own type or constant when it has it, as it can't have most of them twice.
  uint32_t AddType(uint32_t opcode, std::vector<uint32_t> operands);
  uint32_t AddVectorType(uint32_t scalar, uint32_t count);
  /// @brief 0 when the type isn't a scalar.
  uint32_t AddConstant(uint32_t scalar, double value);
  uint32_t AddConstantVector(uint32_t type, std::vector<uint32_t> components);
  /// @brief A type or variable of its own, also when the module has the same one: they can have other decorations.
  uint32_t AddGlobal(uint32_t opcode, uint32_t type, std::vector<uint32_t> operands);
  /// @brief Add the names of everything new before the first decoration, as the module needs them in this order.
  void AddName(uint32_t id, std::string_view name, uint32_t member = kNone);
  void AddDecoration(uint32_t id, uint32_t decoration, std::vector<uint32_t> operands, uint32_t member = kNone);
  /// @brief A variable that all functions share.
  uint32_t AddPrivateVariable(uint32_t type);
  /// @brief Lists a variable in the entry points, those of a pixel shader and so on alike.
  void AddToInterface(uint32_t variable);
  uint32_t NewId() { return bound_++; }
  /// @brief Inserts before an instruction, after what was inserted there already. Returns the new id (0 without a type).
  /// `owner`: Replace() with the same nonzero owner leaves this instruction's operands alone. An instruction without a
  /// result (a store, a barrier) always stays, and so does what it uses.
  uint32_t Insert(uint32_t before, uint32_t opcode, uint32_t type, std::vector<uint32_t> operands, uint32_t owner = 0);
  /// @brief As Insert, with an id from NewId().
  void InsertAs(uint32_t id, uint32_t before, uint32_t opcode, uint32_t type, std::vector<uint32_t> operands, uint32_t owner = 0);
  /// @brief Discards the pixel where the bool is true. OpKill has to end a block, so this calls a function that has it:
  /// the blocks around stay as they are. A module that can demote to a helper invocation does that instead, as DXC then
  /// does for `discard`: the derivatives after it stay defined.
  void InsertKill(uint32_t before, uint32_t condition, uint32_t owner = 0);
  /// @brief What is inserted so far, for the next Commit().
  [[nodiscard]] std::span<const Insertion> Insertions() const { return insertions_; }
  /// @brief A scalar or vector of these components, for use at `before`. An existing id when one is just that.
  uint32_t Compose(uint32_t before, std::span<const Component> components, uint32_t scalar, uint32_t owner = 0);
  /// @brief Every use of `id` becomes `with`, which is inserted before `instruction`. Fails when a use comes earlier, or
  /// when the id is replaced already.
  std::expected<void, std::string> Replace(uint32_t id, uint32_t with, uint32_t instruction, uint32_t owner);
  void SetOperand(uint32_t instruction, uint32_t operand, uint32_t id);
  /// @brief Takes out an instruction without a result. It can't be the end of a block, or the merge before that.
  void Remove(uint32_t instruction);
  /// @brief Makes the changes. What only calculated values that lost their last use by them is removed, `kept` ids only by a
  /// later Commit().
  std::expected<void, std::string> Commit(const std::unordered_set<uint32_t>& kept = {});

 private:
  static constexpr uint32_t kMany = kNone - 1;

  struct Block {
    uint32_t function = 0;
    uint32_t begin = 0;  ///< Its label.
    uint32_t end = 0;    ///< Its last instruction.
    std::vector<uint32_t> predecessors;
    std::vector<uint32_t> successors;
    std::vector<uint32_t> calls;
    uint32_t demote = kNone;  ///< The first instruction that makes it a helper invocation.
    uint32_t dominator = kNone;
    uint32_t order = kNone;  ///< In reverse postorder, kNone when it is never reached.
  };

  struct Function {
    uint32_t first_block = 0;
    uint32_t end_block = 0;
    bool entry_point = false;
    std::vector<uint32_t> parameters;  ///< Ids.
    std::vector<uint32_t> returns;     ///< The reachable instructions that return a value.
    std::vector<uint32_t> callers;     ///< The reachable instructions that call it.
  };

  /// @brief What a pointer points to.
  struct Place {
    uint32_t variable = 0;
    std::vector<uint32_t> path;
    bool exact = true;  ///< False after an index that isn't constant.
  };

  /// @brief Something that writes a variable: a store, or an instruction that may write anything to the place.
  struct Write {
    uint32_t instruction = 0;
    bool store = false;
    Place place;
  };

  struct Variable {
    uint32_t storage = 0;
    bool initialized = false;
    bool parameter = false;                         ///< It's the caller's: a pointer that the function gets.
    bool escaped = false;                           ///< Some of its uses aren't understood.
    uint32_t writer = kNone;                        ///< The function that writes it, kMany for several.
    std::map<uint32_t, std::vector<Write>> writes;  ///< By block, in order.
  };

  /// @brief The stores that can be the last one before a load.
  struct Reaching {
    std::vector<Component> values;
    std::vector<uint32_t> stores;
    bool undefined = false;    ///< The load can come before any store.
    bool from_caller = false;  ///< The same, for a parameter.
    bool unknown = false;
  };

  struct Replacement {
    uint32_t with = 0;
    uint32_t instruction = 0;  ///< `with` is there from it on.
    uint32_t owner = 0;
  };

  void InsertInto(Insertion::Section section, uint32_t before, Instruction instruction, std::vector<uint32_t> operands);
  std::expected<void, std::string> Index();
  std::expected<void, std::string> IndexBlocks();
  void IndexDominators(const Function& function);
  void IndexVariables();
  /// @brief `wanted`: the part of the variable that is read at `instruction`.
  [[nodiscard]] Reaching FindReachingStores(uint32_t instruction, uint32_t variable, std::span<const uint32_t> wanted) const;
  [[nodiscard]] Reaching FindReachingStores(uint32_t load, std::span<const uint32_t> path) const;
  /// @brief Goes back from the instructions of one function. False when a way gets to its begin without a write. `written`:
  /// the functions that write the number whenever they return, as far as they are known. `depth`: of calls in calls.
  bool IsWrittenBefore(std::span<const uint32_t> instructions, const VariablePart& number, std::unordered_map<uint32_t, bool>& written, size_t depth) const;
  bool IsWrittenBy(uint32_t function, const VariablePart& number, std::unordered_map<uint32_t, bool>& written, size_t depth) const;
  /// @brief Takes a value from a call into the function or from a parameter to the caller. False when it is neither.
  bool FollowCall(Component& component) const;
  /// @brief What the last call in `calls` passes, and takes that one off. 0 when it isn't known.
  uint32_t TakeArgument(uint32_t parameter, std::vector<uint32_t>& calls) const;
  [[nodiscard]] const Function* FindFunction(uint32_t id) const;
  [[nodiscard]] const Instruction* FindType(uint32_t type) const;
  /// @brief Whether `first` can run without `second` having run before it.
  [[nodiscard]] bool ComesBefore(uint32_t first, uint32_t second) const;
  std::span<const uint32_t> Keep(std::vector<uint32_t> operands) { return pool_.emplace_back(std::move(operands)); }
  uint32_t Declare(uint32_t opcode, uint32_t type, std::vector<uint32_t> operands);

  std::vector<uint32_t> header_;
  std::deque<std::vector<uint32_t>> pool_;  ///< Owns the operands of the instructions.
  std::vector<Instruction> instructions_;
  uint32_t bound_ = 0;
  uint32_t library_ = 0;               ///< The first import of GLSL.std.450.
  uint32_t kill_ = 0;                  ///< The function of InsertKill().
  uint32_t capabilities_end_ = kNone;  ///< Where a capability can be inserted.
  uint32_t extensions_end_ = kNone;    ///< Where an extension can be inserted.
  uint32_t memory_model_ = kNone;
  uint32_t first_function_ = kNone;
  uint32_t names_end_ = kNone;        ///< Where a name can be inserted.
  uint32_t decorations_end_ = kNone;  ///< Where a decoration can be inserted.

  std::unordered_set<uint32_t> capabilities_;  ///< With those they bring along.
  std::set<std::string, std::less<>> extensions_;
  std::vector<uint32_t> added_capabilities_;
  std::vector<std::string> added_extensions_;

  std::vector<uint32_t> definitions_;  ///< By id.
  std::vector<uint32_t> block_of_;     ///< By instruction.
  std::vector<Block> blocks_;
  std::vector<Function> functions_;
  std::unordered_map<uint32_t, uint32_t> function_of_;  ///< By the id of a function or of a parameter.
  std::unordered_map<uint32_t, Variable> variables_;
  std::unordered_map<uint32_t, Place> pointers_;
  std::unordered_map<uint32_t, uint32_t> names_;             ///< The instruction of its OpName, by id.
  std::map<std::array<uint32_t, 3>, uint32_t> decorations_;  ///< The first operand, by id, member and decoration.
  std::map<std::vector<uint32_t>, uint32_t> declared_;       ///< Types and constants, by opcode, type and operands.
  mutable uint64_t blocks_visited_ = 0;                      ///< By FindReachingStores, to give up on a hostile module.

  std::vector<Insertion> insertions_;
  std::unordered_set<uint32_t> taken_out_;                           ///< Instructions, by Remove().
  std::unordered_map<uint32_t, uint32_t> inserted_types_;            ///< Type by id.
  std::unordered_map<uint32_t, Instruction> inserted_declarations_;  ///< By id.
  std::unordered_map<uint32_t, Replacement> replacements_;
  std::unordered_set<uint32_t> maybe_unused_;
};

}  // namespace dxp::spirv
