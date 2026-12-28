// A SPIR-V recipe can do what an SM5 or SM6 recipe can. Each row is one ability, a small shader (tests/shaders/parity), a
// recipe for each backend, and the numbers that all three have to give:
// - SM5 and SM6: D3D12 draws with the patched shader on WARP, its software adapter. Without D3D12 they are only patched.
// - SPIR-V 1.0 and 1.6: the validator accepts the patched module, and the interpreter runs it for each pixel.
// - What doesn't show in a number (a flag of a declaration, the report) is compared in the text or the report.
// The original shader is drawn too, and has to give something else. A backend without a recipe has the reason.

#include <algorithm>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <regex>
#include <string>
#include <vector>

#include <dxp/sm5/Recipe.hpp>
#include <dxp/sm6/Recipe.hpp>

#include "tests/helper/ParityScene.hpp"
#include "tests/helper/SpirvRecipeHelper.hpp"

using namespace parity;
using spirv_test::Check;
using spirv_test::CheckValid;

namespace {

enum class Backend : uint8_t { Sm5,
                               Sm6,
                               Spirv10,
                               Spirv16 };
constexpr Backend kBackends[] = {Backend::Sm5, Backend::Sm6, Backend::Spirv10, Backend::Spirv16};
constexpr const char* kNames[] = {"SM5", "SM6", "SPIR-V 1.0", "SPIR-V 1.6"};
const char* NameOf(Backend backend) { return kNames[static_cast<size_t>(backend)]; }
bool IsSpirv(Backend backend) { return backend >= Backend::Spirv10; }

/// @brief A pixel, and what the vertex shader gives it.
struct Pixel {
  Fragment fragment;
  Four color;
  Four extra;
  uint32_t Index() const { return (fragment.y * kSize) + fragment.x; }
};

/// @brief What a pixel shader writes. Without a target it stays empty.
struct Written {
  std::optional<Four> target0;
  std::optional<Four> target1;
  std::optional<double> depth = std::nullopt;  ///< Compared if it's known.
};

struct Row {
  std::string name;
  std::string shader;
  std::string sm5;
  std::string sm6;
  std::string spirv;
  std::function<Written(const Pixel&)> expected;                                                       ///< Without it the recipe changes nothing.
  std::map<std::string, Resource> added = {};                                                          ///< By handle.
  std::map<std::string, std::function<std::vector<double>(const std::vector<double>&)>> buffers = {};  ///< What a UAV has at the end, from what it had.
  std::function<void(const dxp::RecipeReport&, Backend)> check = {};
  std::string vertex = "vertex";
  std::string sm5_reason = {};  ///< Why there is no recipe.
  std::string sm6_reason = {};
  std::vector<std::string> vertex_recipes = {};  ///< For SM5, SM6 and SPIR-V, when the vertex shader changes too.
  std::string spirv10_error = {};                ///< What the recipe says to SPIR-V 1.0, for what only newer versions have.
};

// ── The scene ───────────────────────────────────────────────────────────────

constexpr Four kTint = {0.5, 0.75, 1.25, 2.0};
constexpr Four kOffset = {0.1, 0.2, 0.3, 0.0};

/// @brief As in parity.hlsl.
Four Corner(uint32_t id) {
  constexpr double kCorners[3][2] = {{0, 5}, {0, -5}, {5, 0}};
  const double w = 1U << (id % 3);
  return {kCorners[id % 3][0] * (id < 3 ? -w : w), kCorners[id % 3][1] * w, 0.5 * w, w};
}
Four ColorOf(uint32_t id) { return {(id % 3) * 0.75, 1.5 - ((id % 3) * 0.5), id * 0.125, 0.25 + ((id % 3) * 0.25)}; }
Four ExtraOf(uint32_t id) { return {static_cast<double>(id), static_cast<double>((id % 3) * (id % 3)), 1.0, 6.0 - id}; }

std::vector<Four> AllOf(Four (*of)(uint32_t)) {
  std::vector<Four> all;
  for (uint32_t id = 0; id < 6; ++id) all.push_back(of(id));
  return all;
}

Resource Words(const std::string& kind, uint32_t count, uint32_t stride = 0, bool is_uav = false) {
  Resource buffer{.kind = kind, .is_uav = is_uav, .stride = stride};
  for (uint32_t i = 0; i < count; ++i) buffer.words.push_back(Bits(10.0 + i));
  return buffer;
}
Resource Constants(std::vector<uint32_t> words) { return {.kind = "CBuffer", .words = std::move(words)}; }
Resource Zeros(const std::string& kind, uint32_t count, uint32_t stride = 0) { return {.kind = kind, .words = std::vector<uint32_t>(count), .is_float = false, .is_uav = true, .stride = stride}; }
const Resource kSampler = {.kind = "Sampler"};

/// @brief The shader's own resources, which have other places in SPIR-V.
Bindings OwnOf(const std::string& shader, Backend backend) {
  const auto place = [&](uint32_t register_index, uint32_t binding) { return Place{IsSpirv(backend) ? binding : register_index, 0}; };
  if (shader == "dithered") return {};
  Bindings own;
  if (shader != "logged") own["Frame"] = {Constants({Bits(kTint[0]), Bits(kTint[1]), Bits(kTint[2]), Bits(kTint[3]), Bits(kOffset[0]), Bits(kOffset[1]), Bits(kOffset[2]), 3}), place(0, 0)};
  if (shader == "logged" || shader == "early") own["log"] = {Words("RawBuffer", kPixels, 0, true), place(1, 4)};
  if (shader == "graded") {
    own["scene"] = {Texture("Texture2D", 4, 4), place(0, 1)};
    own["grade"] = {Texture("Texture3D", 4, 4, 4), place(2, 2)};
    own["point_clamp"] = {kSampler, place(0, 3)};
    own["lights"] = {Words("StructuredBuffer", 9, 12), place(3, 5)};
  }
  return own;
}

Four Sampled(const Resource& texture, std::vector<double> at, uint32_t opcode = SpvOpImageSampleExplicitLod) {
  at.resize(texture.Coordinates());
  const std::vector<double> read = ReadTexture(texture, opcode, at);
  return {read[0], read[1], read[2], read[3]};
}

Four operator*(const Four& a, const Four& b) { return {a[0] * b[0], a[1] * b[1], a[2] * b[2], a[3] * b[3]}; }
Four operator*(const Four& a, double b) { return a * Four{b, b, b, b}; }
Four operator+(const Four& a, const Four& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2], a[3] + b[3]}; }
Four All(double number) { return {number, number, number, number}; }
double Saturate(double number) { return std::clamp(number, 0.0, 1.0); }

constexpr Four kDithered = {0.75, 0.75, 0.75, 1.0};

/// @brief What the shaders write without a recipe.
Written Original(const std::string& shader, const Pixel& pixel) {
  const Four tinted = pixel.color * kTint;
  if (shader == "clamped") return {Four{Saturate(tinted[0]), Saturate(tinted[1]), Saturate(tinted[2]), Saturate(tinted[3])}};
  if (shader == "early") return {pixel.fragment.x == 0 ? pixel.color + kTint : tinted};
  if (shader == "logged") return {pixel.color};
  if (shader == "cut") return {pixel.color[1] * kTint[3] < 2.6 ? std::nullopt : std::optional(pixel.color)};
  if (shader == "graded") {
    const Bindings own = OwnOf(shader, Backend::Sm5);
    const Four scene = Sampled(own.at("scene").resource, {(pixel.fragment.x + 0.5) / kSize, (pixel.fragment.y + 0.5) / kSize});
    return {Sampled(own.at("grade").resource, {scene[0], scene[1], scene[2]}) + (Four{13.0, 14.0, 15.0, 0.0} * kOffset)};
  }
  if (shader == "dithered") {
    // The opacity grows to the right, from 2 to 14 of 16 levels.
    const uint32_t mixed = pixel.fragment.x ^ pixel.fragment.y;
    const uint32_t phase = ((mixed & 1) << 3) | ((pixel.fragment.y & 1) << 2) | (mixed & 2) | (pixel.fragment.y >> 1);
    return {phase >= (pixel.fragment.x * 4) + 2 ? std::nullopt : std::optional(kDithered)};
  }
  return {tinted};
}

std::string Disassemble(const Bytes& shader) {
  Microsoft::WRL::ComPtr<ID3DBlob> text;
  if (FAILED(D3DDisassemble(shader.data(), shader.size(), 0, nullptr, &text))) return {};
  return static_cast<const char*>(text->GetBufferPointer());
}

// ── Recipes ─────────────────────────────────────────────────────────────────

std::string Recipe(const std::string& steps, const std::string& env = "") { return "version: 1\n" + (env.empty() ? "" : "env: {" + env + "}\n") + "steps:\n" + steps; }
/// @brief `lines` are the lists of the step, each on a line of its own.
std::string Add(const std::string& lines) { return "  - kind: add_resource\n    name: add\n" + lines; }
std::string Rule(const std::string& mode, const std::string& match, const std::string& emit, const std::string& name = "rule", const std::string& matches = "first") {
  return "  - kind: apply_rule\n    name: " + name + "\n    rewrite_mode: " + mode + "\n    match_mode: " + matches + "\n    rule:\n" + (match.empty() ? "" : "      match: " + match + "\n") + (emit.empty() ? "" : "      emit:\n" + emit);
}

// SM5: registers. A handle is written with a mask and read with a swizzle.
std::string Operand(const std::string& type, const std::string& what, const std::string& mode, const std::string& components) { return "{type: " + type + ", " + what + ", components: {selection_mode: " + mode + ", value: " + components + "}}"; }
std::string Handle(const std::string& name) { return "handle: {name: " + name + "}"; }
std::string To(const std::string& temp, const std::string& mask) { return Operand("temp", Handle(temp), "mask", mask); }
std::string From(const std::string& temp, const std::string& swizzle = "xyzw") { return Operand("temp", Handle(temp), "swizzle", swizzle); }
std::string Out(const std::string& output, const std::string& mask = "xyzw") { return Operand("output", Handle(output), "mask", mask); }
std::string Input(const std::string& input, const std::string& swizzle = "xyzw") { return Operand("input", Handle(input), "swizzle", swizzle); }
std::string Color(const std::string& swizzle = "xyzw") { return Operand("input", "immediates_u32: [1]", "swizzle", swizzle); }
std::string Tex(const std::string& texture, const std::string& swizzle = "xyzw") { return Operand("resource", Handle(texture), "swizzle", swizzle); }
std::string Uav(const std::string& uav) { return Operand("unordered_access_view", Handle(uav), "swizzle", "xyzw"); }
std::string UavTo(const std::string& uav, const std::string& mask) { return Operand("unordered_access_view", Handle(uav), "mask", mask); }
std::string Samp(const std::string& sampler) { return "{type: sampler, " + Handle(sampler) + "}"; }
std::string F(const std::string& numbers) { return "{type: immediate32, immediates_f32: [" + numbers + "]}"; }
std::string U(const std::string& numbers) { return "{type: immediate32, immediates_u32: [" + numbers + "]}"; }
std::string Capture(const std::string& name) { return "{capture: " + name + "}"; }
std::string I(const std::string& opcode, const std::vector<std::string>& operands, const std::string& more = "") {
  std::string list;
  for (const std::string& operand : operands) list += (list.empty() ? "" : ", ") + operand;
  return "        - {opcode: " + opcode + more + ", operands: [" + list + "]}\n";
}
/// @brief Before and after count from the start of an SM5 shader, so what goes next to an instruction replaces it with itself.
const std::string kItself = "        - {capture: itself}\n";
const std::string kLastReturn = "before_last_return";
const std::string kShown5 = "    update_metadata: true\n    outputs: [{handle: shown, semantic_name: SV_Target, semantic_index: 1}]\n";

// SM6: DXIL's intrinsics, one number at a time.
std::string Op(const std::string& opcode, const std::string& type, const std::string& name, const std::vector<std::string>& operands, const std::string& more = "") {
  return I(opcode, operands, (type.empty() ? "" : ", result_component_type: " + type) + (name.empty() ? "" : ", name: " + name) + more);
}
std::string Int(int index, const std::string& number) { return std::format("{{index: {}, kind: constant, constant_int_values: [{}]}}", index, number); }
std::string Flt(int index, const std::string& number) { return std::format("{{index: {}, kind: constant, constant_float_values: [{}]}}", index, number); }
std::string Of(int index, const std::string& name) { return std::format("{{index: {}, capture: {}}}", index, name); }
std::string Res(int index, const std::string& handle) { return std::format("{{index: {}, kind: resource, handle: {}}}", index, handle); }
std::string None(int index) { return std::format("{{index: {}, kind: undefined}}", index); }
std::string Part(const std::string& name, const std::string& aggregate, int index) { return std::format("        - {{name: {}, aggregate: {}, extract_index: {}}}\n", name, aggregate, index); }
std::string Load6(const std::string& name, const std::string& input, int component, const std::string& type = "F32") { return Op("LoadInput", type, name, {Int(1, input), Int(2, "0"), Int(3, std::to_string(component)), None(4)}); }
/// @brief c0 to c3, the shader's color.
std::string Color6() { return Load6("c0", "1", 0) + Load6("c1", "1", 1) + Load6("c2", "1", 2) + Load6("c3", "1", 3); }
std::string Store6(const std::string& output, int component, const std::string& value) { return Op("StoreOutput", "F32", "", {Int(1, output), Int(2, "0"), Int(3, std::to_string(component)), value}); }
/// @brief Four values to the second target. One that starts with a digit is a constant.
std::string Show6(const std::vector<std::string>& values) {
  std::string text;
  for (int i = 0; i < 4; ++i) text += Store6("shown", i, std::isdigit(static_cast<unsigned char>(values[i][0])) != 0 ? Flt(4, values[i]) : Of(4, values[i]));
  return text;
}
/// @brief The four parts of a read to the second target.
std::string ShowRead6(const std::string& read) { return Part("part0", read, 0) + Part("part1", read, 1) + Part("part2", read, 2) + Part("part3", read, 3) + Show6({"part0", "part1", "part2", "part3"}); }
const std::string kRet6 = "[{opcode: ret}]";
const std::string kShown6 = "    outputs: [{handle: shown, semantic_name: SV_Target, semantic_index: 1}]\n";

// SPIR-V: YAML as it is.
std::string E(const std::string& entry) { return "        - {" + entry + "}\n"; }
std::string Show(const std::string& value) { return E("opcode: StoreOutput, operands: [{handle: shown}, " + value + "]"); }
const std::string kReturn = "{opcode: Return, entry_point: true}";
const std::string kShown = "    outputs: [{handle: shown, location: 1}]\n";
const std::string kColor = "{handle: color, location: 0}";

// ── The table ───────────────────────────────────────────────────────────────

// clang-format off
void AddPlaces(std::vector<Row>& rows) {
  // The shader writes a number into its buffer. The rule reads the same place, so the number tells when it ran.
  const auto around5 = [](const std::string& before, const std::string& after) {
    return Recipe(Add(kShown5 + "    temps: [old]\n") + Rule("replace", "[{opcode: store_raw, capture: itself, operands: [{any: true}, {capture: place}, {any: true}]}]",
        before + I("ld_raw", {To("old", "x"), Capture("place"), Operand("unordered_access_view", "immediates_u32: [1]", "swizzle", "xyzw")}) + I("mov", {Out("shown"), From("old", "xxxx")}) + after));
  };
  const auto around6 = [](const std::string& mode) {
    return Recipe(Add(kShown6) + Rule(mode, "[{opcode: BufferStore, operands: [{index: 1, capture: log_buffer}, {index: 2, capture: place}]}]",
        Op("BufferLoad", "I32", "read", {Of(1, "log_buffer"), Of(2, "place"), None(3)}) + Part("bits", "read", 0) + Op("bitcast", "F32", "old", {Of(0, "bits")}) + Show6({"old", "old", "old", "old"})));
  };
  const auto around = [](const std::string& mode) {
    return Recipe(Add(kShown) + Rule(mode, "{opcode: Store, operands: [{resource: {set: 0, binding: 4}, capture: place}]}",
        E("name: bits, opcode: Load, operands: [{capture: place}]") + E("name: old, opcode: Bitcast, result_component_type: F32, operands: [{capture: bits}]") + Show("{capture: old}")));
  };
  rows.push_back({"1 before an instruction", "logged", around5("", kItself), around6("before"), around("before"),
      [](const Pixel& pixel) { return Written{pixel.color, All(10.0 + pixel.Index())}; }});
  rows.push_back({"1 after an instruction", "logged", around5(kItself, ""), around6("after"), around("after"),
      [](const Pixel& pixel) { return Written{pixel.color, All(pixel.color[0])}; }});

  rows.push_back({"1 before the end", "plain",
      Recipe(Add(kShown5) + Rule(kLastReturn, "", I("mov", {Out("shown"), Color("wzyx")}))),
      Recipe(Add(kShown6) + Rule("before", kRet6, Color6() + Show6({"c3", "c2", "c1", "c0"}))),
      Recipe(Add(kShown + "    inputs: [" + kColor + "]\n") + Rule("before", kReturn, Show("{handle: color, components: wzyx}"))),
      [](const Pixel& pixel) { return Written{pixel.color * kTint, Four{pixel.color[3], pixel.color[2], pixel.color[1], pixel.color[0]}}; }});

  // FXC writes two returns, DXC one.
  rows.push_back({"1 before every end", "early",
      Recipe(Add(kShown5) + Rule("replace", "[{opcode: ret, capture: itself}]", I("mov", {Out("shown"), Color("wzyx")}) + kItself, "rule", "match_all")),
      Recipe(Add(kShown6) + Rule("before", kRet6, Color6() + Show6({"c3", "c2", "c1", "c0"}), "rule", "match_all")),
      Recipe(Add(kShown + "    inputs: [" + kColor + "]\n") + Rule("before", kReturn, Show("{handle: color, components: wzyx}"), "rule", "match_all")),
      [](const Pixel& pixel) { return Written{pixel.fragment.x == 0 ? pixel.color + kTint : pixel.color * kTint, Four{pixel.color[3], pixel.color[2], pixel.color[1], pixel.color[0]}}; }});
}

void AddWithoutResult(std::vector<Row>& rows) {
  const auto doubled = [](const std::vector<double>&) {
    std::vector<double> numbers(kPixels);
    for (const Fragment& fragment : Rasterize(AllOf(Corner))) numbers[(fragment.y * kSize) + fragment.x] = fragment.Mix(std::span<const Four, 3>(AllOf(ColorOf).data() + (fragment.primitive * 3), 3), fragment.perspective)[0] * 2.0;
    return numbers;
  };
  rows.push_back({"2 replace a store", "logged",
      Recipe(Add("    temps: [twice]\n") + Rule("replace", "[{opcode: store_raw, operands: [{any: true}, {capture: place}, {any: true}]}]",
          I("add", {To("twice", "x"), Color("xxxx"), Color("xxxx")}) + I("store_raw", {Operand("unordered_access_view", "immediates_u32: [1]", "mask", "x"), Capture("place"), From("twice", "xxxx")}))),
      Recipe(Rule("replace", "[{opcode: BufferStore, operands: [{index: 1, capture: log_buffer}, {index: 2, capture: place}]}]",
          Load6("c0", "1", 0) + Op("fadd", "F32", "twice", {Of(0, "c0"), Of(1, "c0")}) + Op("bitcast", "I32", "bits", {Of(0, "twice")}) +
          Op("BufferStore", "I32", "", {Of(1, "log_buffer"), Of(2, "place"), None(3), Of(4, "bits"), None(5), None(6), None(7), Int(8, "1")}))),
      Recipe(Add("    inputs: [" + kColor + "]\n") + Rule("replace", "{opcode: Store, operands: [{resource: {set: 0, binding: 4}, capture: place}]}",
          E("name: twice, opcode: FAdd, operands: [{handle: color, components: x}, {handle: color, components: x}]") + E("name: bits, opcode: Bitcast, result_component_type: U32, operands: [{capture: twice}]") + E("opcode: Store, operands: [{capture: place}, {capture: bits}]"))),
      [](const Pixel& pixel) { return Written{pixel.color}; }, {}, {{"log", doubled}}});

  // FXC has one instruction for it. DXC has a branch, so there the rules change what it asks.
  rows.push_back({"2 take a discard out", "cut",
      Recipe(Rule("replace", "[{opcode: discard}]", I("nop", {}))),
      Recipe(Rule("replace", "[{opcode: fcmp, capture: is_cut}]", Op("trunc", "I1", "no", {"{index: 0, kind: constant, component_type: I32, constant_int_values: [0]}"}, ", replace_captured: is_cut"))),
      Recipe(Rule("replace", "{opcode: FOrdLessThan, capture: is_cut, operands: [{capture: value}, {constant: 2.6}]}", E("opcode: FOrdLessThan, operands: [{capture: value}, {constant: -1000}], replace_captured: is_cut"))),
      [](const Pixel& pixel) { return Written{pixel.color}; }});

  // SM6 can't emit a comparison, but a bool from an integer.
  rows.push_back({"2 discard a pixel", "plain",
      Recipe(Add("    temps: [is_cut]\n") + Rule(kLastReturn, "", I("ge", {To("is_cut", "x"), Color("xxxx"), F("0.25")}) + I("discard", {From("is_cut", "xxxx")}, ", test_boolean: 1"))),
      Recipe(Rule("before", kRet6, Load6("c0", "1", 0) + Op("fmul", "F32", "scaled", {Of(0, "c0"), Flt(1, "4")}) + Op("FMin", "F32", "limited", {Of(1, "scaled"), Flt(2, "1")}) + Op("fptoui", "I32", "whole", {Of(0, "limited")}) + Op("trunc", "I1", "is_cut", {Of(0, "whole")}) + Op("Discard", "", "", {Of(1, "is_cut")}))),
      Recipe(Add("    inputs: [" + kColor + "]\n") + Rule("before", kReturn, E("opcode: Kill, operands: [{opcode: FOrdGreaterThanEqual, operands: [{handle: color, components: x}, {constant: 0.25}]}]"))),
      [](const Pixel& pixel) { return Written{pixel.color[0] >= 0.25 ? std::nullopt : std::optional(pixel.color * kTint)}; }});
}

void AddTextures(std::vector<Row>& rows) {
  struct Kind {
    std::string kind;
    Resource texture;
  };
  const std::vector<Kind> kinds = {
      {"texture1d", Texture("Texture1D", 8)}, {"texture1darray", Texture("Texture1DArray", 8, 1, 3)},
      {"texture2d", Texture("Texture2D", 4, 8)}, {"texture2darray", Texture("Texture2DArray", 4, 8, 3)},
      {"texture3d", Texture("Texture3D", 4, 8, 4)}, {"texturecube", Texture("TextureCube", 4, 4, 6)}, {"texturecubearray", Texture("TextureCubeArray", 4, 4, 12)},
  };
  // The coordinate is the color, moved so that it has both signs, and the layer of a cube is 1.
  for (const Kind& kind : kinds) {
    const Four moved = kind.texture.Is("Cube") ? Four{-0.4, -1.2, -0.3, 0.5} : Four{-0.7, -0.9, -0.3, 0.5};
    const std::string list = std::format("{}, {}, {}, {}", moved[0], moved[1], moved[2], moved[3]);
    const uint32_t count = kind.texture.Coordinates();
    std::string coordinates = Color6();
    std::vector<std::string> operands = {Res(1, "added"), Res(2, "nearest")};
    for (int i = 0; i < 4; ++i) {
      coordinates += Op("fadd", "F32", std::format("at{}", i), {Of(0, std::format("c{}", i)), Flt(1, std::format("{}", moved[i]))});
      operands.push_back(i < static_cast<int>(count) ? Of(3 + i, std::format("at{}", i)) : None(3 + i));
    }
    for (int i = 0; i < 3; ++i) operands.push_back(!kind.texture.Is("Cube") && i < static_cast<int>(kind.texture.Dimensions()) ? Int(7 + i, "0") : None(7 + i));
    operands.push_back(Flt(10, "0"));
    rows.push_back({"3 " + kind.texture.kind, "plain",
        Recipe(Add(kShown5 + "    temps: [at]\n    textures: [{handle: added, dimension: " + kind.kind + "}]\n    samplers: [{handle: nearest}]\n") +
            Rule(kLastReturn, "", I("add", {To("at", "xyzw"), Color(), F(list)}) + I("sample_l", {Out("shown"), From("at"), Tex("added"), Samp("nearest"), F("0")}))),
        Recipe(Add(kShown6 + "    textures: [{handle: added, kind: " + kind.texture.kind + "}]\n    samplers: [{handle: nearest}]\n") +
            Rule("before", kRet6, coordinates + Op("SampleLevel", "F32", "read", operands) + ShowRead6("read"))),
        Recipe(Add(kShown + "    inputs: [" + kColor + "]\n    textures: [{handle: added, kind: " + kind.texture.kind + "}]\n    samplers: [{handle: nearest}]\n") +
            Rule("before", kReturn, E("name: at, opcode: FAdd, operands: [{handle: color}, {constant: [" + list + "]}]") +
                Show("{opcode: ImageSampleExplicitLod, operands: [{handle: added}, {handle: nearest}, {capture: at, components: " + std::string("xyzw").substr(0, count) + "}, {constant: 0}]}"))),
        [=, texture = kind.texture](const Pixel& pixel) {
          const Four at = pixel.color + moved;
          return Written{pixel.color * kTint, Sampled(texture, {at.begin(), at.end()})};
        }, {{"added", kind.texture}, {"nearest", kSampler}}});
  }

  for (const bool is_array : {false, true}) {
    const Resource texture = is_array ? Texture("Texture2DMSArray", 4, 4, 3) : Texture("Texture2DMS", 4, 4);
    rows.push_back({"3 " + texture.kind, "plain",
        Recipe(Add(kShown5 + "    textures: [{handle: added, dimension: " + (is_array ? "texture2dmsarray" : "texture2dms") + "}]\n") +
            Rule(kLastReturn, "", I("ld_ms", {Out("shown"), U("1, 2, 2, 0"), Tex("added"), U("3")}))),
        Recipe(Add(kShown6 + "    textures: [{handle: added, kind: " + texture.kind + "}]\n") +
            Rule("before", kRet6, Op("TextureLoad", "F32", "read", {Res(1, "added"), Int(2, "3"), Int(3, "1"), Int(4, "2"), is_array ? Int(5, "2") : None(5), None(6), None(7), None(8)}) + ShowRead6("read"))),
        Recipe(Add(kShown + "    textures: [{handle: added, kind: " + texture.kind + "}]\n") +
            Rule("before", kReturn, Show("{opcode: ImageFetch, operands: [{handle: added}, {constant: [1, 2" + std::string(is_array ? ", 2" : "") + "]}, {image_operand: Sample, constant: 3}]}"))),
        [=](const Pixel& pixel) {
          const uint32_t texel = ((is_array ? 2 : 0) * kSamples) + 3;
          return Written{pixel.color * kTint, Four{texture.Number(texel, 0), texture.Number(texel, 1), texture.Number(texel, 2), texture.Number(texel, 3)}};
        }, {{"added", texture}}});
  }

  // Other ways to read and ask a texture.
  const Resource wide = Texture("Texture2D", 8, 4);
  rows.push_back({"3 gather, offset, gradients and size", "plain",
      Recipe(Add(kShown5 + "    temps: [near, moved, sloped, size]\n    textures: [{handle: added, dimension: texture2d}]\n    samplers: [{handle: nearest}]\n") + Rule(kLastReturn, "",
          I("gather4", {To("near", "xyzw"), Color(), Tex("added"), Operand("sampler", Handle("nearest"), "select", "y")}) +
          I("sample_l", {To("moved", "xyzw"), Color(), Tex("added"), Samp("nearest"), F("0")}, ", extended_opcodes: [{type: sample_controls, sample_controls: {u: 1, v: -1, w: 0}}]") +
          I("sample_d", {To("sloped", "xyzw"), Color(), Tex("added"), Samp("nearest"), F("0.5, 0, 0, 0"), F("0, 0.5, 0, 0")}) +
          I("resinfo", {To("size", "xyzw"), U("0"), Tex("added")}) +
          I("mov", {Out("shown", "x"), From("near", "xxxx")}) + I("mov", {Out("shown", "y"), From("moved", "yyyy")}) + I("mov", {Out("shown", "z"), From("sloped", "zzzz")}) + I("mov", {Out("shown", "w"), From("size", "xxxx")}))),
      Recipe(Add(kShown6 + "    textures: [{handle: added, kind: Texture2D}]\n    samplers: [{handle: nearest}]\n") + Rule("before", kRet6, Color6() +
          Op("TextureGather", "F32", "near", {Res(1, "added"), Res(2, "nearest"), Of(3, "c0"), Of(4, "c1"), None(5), None(6), Int(7, "0"), Int(8, "0"), Int(9, "1")}) +
          Op("SampleLevel", "F32", "moved", {Res(1, "added"), Res(2, "nearest"), Of(3, "c0"), Of(4, "c1"), None(5), None(6), Int(7, "1"), Int(8, "-1"), None(9), Flt(10, "0")}) +
          Op("SampleGrad", "F32", "sloped", {Res(1, "added"), Res(2, "nearest"), Of(3, "c0"), Of(4, "c1"), None(5), None(6), Int(7, "0"), Int(8, "0"), None(9), Flt(10, "0.5"), Flt(11, "0"), None(12), Flt(13, "0"), Flt(14, "0.5"), None(15), None(16)}) +
          Op("GetDimensions", "", "size", {Res(1, "added"), Int(2, "0")}) +
          Part("a", "near", 0) + Part("b", "moved", 1) + Part("c", "sloped", 2) + Part("whole", "size", 0) + Op("uitofp", "F32", "d", {Of(0, "whole")}) + Show6({"a", "b", "c", "d"}))),
      Recipe(Add(kShown + "    inputs: [" + kColor + "]\n    textures: [{handle: added}]\n    samplers: [{handle: nearest}]\n") + Rule("before", kReturn,
          E("name: near, opcode: ImageGather, operands: [{handle: added}, {handle: nearest}, {handle: color, components: xy}, {constant: 1}]") +
          E("name: moved, opcode: ImageSampleExplicitLod, operands: [{handle: added}, {handle: nearest}, {handle: color, components: xy}, {constant: 0}, {image_operand: ConstOffset, constant: [1, -1]}]") +
          E("name: sloped, opcode: ImageSampleExplicitLod, operands: [{handle: added}, {handle: nearest}, {handle: color, components: xy}, {image_operand: Grad, constant: [0.5, 0]}, {image_operand: Grad, constant: [0, 0.5]}]") +
          E("name: size, opcode: ConvertUToF, result_component_type: F32, operands: [{opcode: ImageQuerySizeLod, operands: [{handle: added}, {constant: 0}], components: x}]") +
          Show("{opcode: CompositeConstruct, operands: [{capture: near, components: x}, {capture: moved, components: y}, {capture: sloped, components: z}, {capture: size}]}"))),
      [=](const Pixel& pixel) {
        const std::vector<double> at = {pixel.color[0], pixel.color[1]};
        const Four near = {ReadTexture(wide, SpvOpImageGather, std::vector<double>{at[0], at[1], 1.0})[0]};
        const Four moved_by = {ReadTexture(wide, SpvOpImageSampleExplicitLod, std::vector<double>{at[0], at[1], SpvImageOperandsConstOffsetMask, 1.0, -1.0})[1]};
        return Written{pixel.color * kTint, Four{near[0], moved_by[0], Sampled(wide, at)[2], 8.0}};
      }, {{"added", wide}, {"nearest", kSampler}}});

  const Resource depth = Texture("Texture2D", 4, 4, 1, 1);
  rows.push_back({"6 comparison sampler", "plain",
      Recipe(Add(kShown5 + "    textures: [{handle: added, dimension: texture2d}]\n    samplers: [{handle: compare, mode: comparison}]\n") + Rule(kLastReturn, "", I("sample_c_lz", {Out("shown"), Color(), Tex("added", "xxxx"), Samp("compare"), F("0.75")}))),
      "",
      Recipe(Add(kShown + "    inputs: [" + kColor + "]\n    textures: [{handle: added}]\n    samplers: [{handle: compare}]\n") + Rule("before", kReturn, Show("{opcode: ImageSampleDrefExplicitLod, operands: [{handle: added}, {handle: compare}, {handle: color, components: xy}, {constant: 0.75}, {constant: 0}]}"))),
      [=](const Pixel& pixel) { return Written{pixel.color * kTint, All(Sampled(depth, {pixel.color[0], pixel.color[1]})[0] >= 0.75 ? 1.0 : 0.0)}; },
      {{"added", depth}, {"compare", {.kind = "ComparisonSampler"}}}, {}, {}, "vertex", "", "SM6 recipes add only samplers that don't compare"});
}

void AddBuffers(std::vector<Row>& rows) {
  // SM5 finds a free register for each of its lists without a look at the others, so they are written there.
  const Resource typed = {.kind = "TypedBuffer", .size = {8, 1, 1}, .words = Texture("Texture1D", 8).words};
  rows.push_back({"5 read raw, structured and typed buffers", "plain",
      Recipe(Add(kShown5 + "    raw_resources: [{handle: raw, register_index: 0}]\n    structured_resources: [{handle: items, register_index: 1, stride: 12}]\n    textures: [{handle: typed, register_index: 2, dimension: buffer}]\n") + Rule(kLastReturn, "",
          I("ld_raw", {Out("shown", "x"), U("20"), Tex("raw", "xxxx")}) + I("ld_structured", {Out("shown", "y"), U("2"), U("4"), Tex("items", "xxxx")}) + I("ld", {Out("shown", "zw"), U("5, 0, 0, 0"), Tex("typed", "xyxy")}))),
      Recipe(Add(kShown6 + "    textures: [{handle: raw, kind: RawBuffer, element_type: U32}, {handle: items, kind: StructuredBuffer, vector_width: 3}, {handle: typed, kind: TypedBuffer}]\n") + Rule("before", kRet6,
          Op("BufferLoad", "I32", "read0", {Res(1, "raw"), Int(2, "20"), None(3)}) + Part("bits", "read0", 0) + Op("bitcast", "F32", "a", {Of(0, "bits")}) +
          Op("BufferLoad", "F32", "read1", {Res(1, "items"), Int(2, "2"), Int(3, "4")}) + Part("b", "read1", 0) + Op("BufferLoad", "F32", "read2", {Res(1, "typed"), Int(2, "5"), None(3)}) + Part("c", "read2", 0) + Part("d", "read2", 1) + Show6({"a", "b", "c", "d"}))),
      Recipe(Add(kShown + "    textures: [{handle: raw, kind: RawBuffer}, {handle: items, kind: StructuredBuffer, stride: 12}, {handle: typed, kind: TypedBuffer}]\n") + Rule("before", kReturn,
          Show("{opcode: CompositeConstruct, operands: [{opcode: RawBufferLoad, operands: [{handle: raw}, {constant: 20}]}, {opcode: RawBufferLoad, operands: [{handle: items}, {constant: 2}, {constant: 4}]}, {opcode: ImageFetch, operands: [{handle: typed}, {constant: 5}], components: xy}]}"))),
      [=](const Pixel& pixel) { return Written{pixel.color * kTint, Four{15.0, 17.0, typed.Number(5, 0), typed.Number(5, 1)}}; },
      {{"raw", Words("RawBuffer", 8)}, {"items", Words("StructuredBuffer", 9, 12)}, {"typed", typed}}, {},
      [](const dxp::RecipeReport& report, Backend backend) {
        if (!IsSpirv(backend)) return;
        const std::string text = spirv_test::TextOf(report.output_bytes);
        const std::regex read_only("OpMemberDecorate %\\S+ 0 NonWritable\n");
        Check(std::distance(std::sregex_iterator(text.begin(), text.end(), read_only), {}) == 2, "5: the raw and the structured buffer are read-only");
      }});

  const auto colors = [](uint32_t components) {
    return [components](const std::vector<double>&) {
      std::vector<double> numbers(kPixels * components);
      for (const Fragment& fragment : Rasterize(AllOf(Corner))) {
        const Four color = fragment.Mix(std::span<const Four, 3>(AllOf(ColorOf).data() + (fragment.primitive * 3), 3), fragment.perspective);
        for (uint32_t i = 0; i < components; ++i) numbers[(((fragment.y * kSize) + fragment.x) * components) + i] = color[i];
      }
      return numbers;
    };
  };
  const auto unchanged = [](const Pixel& pixel) { return Written{pixel.color}; };
  const std::string position6 = Load6("p0", "0", 0) + Load6("p1", "0", 1) + Op("fptoui", "I32", "x", {Of(0, "p0")}) + Op("fptoui", "I32", "y", {Of(0, "p1")});
  const std::string kPosition = "    inputs: [" + kColor + ", {handle: position, built_in: FragCoord}]\n";
  Resource history = Zeros("Texture2D", kPixels * 4);
  history.size = {kSize, kSize, 1};
  history.is_float = true;
  rows.push_back({"4 typed UAV, coherent", "logged",
      Recipe(Add("    temps: [at]\n    uavs: [{handle: history, kind: typed, dimension: texture2d, globally_coherent: true}]\n") + Rule(kLastReturn, "",
          I("ftou", {To("at", "xyzw"), Operand("input", "immediates_u32: [0]", "swizzle", "xyyy")}) + I("store_uav_typed", {UavTo("history", "xyzw"), From("at"), Color()}))),
      Recipe(Add("    uavs: [{handle: history, kind: Texture2D, is_read_write: true}]\n") + Rule("before", kRet6, Color6() + position6 +
          Op("TextureStore", "F32", "", {Res(1, "history"), Of(2, "x"), Of(3, "y"), None(4), Of(5, "c0"), Of(6, "c1"), Of(7, "c2"), Of(8, "c3"), Int(9, "15")}))),
      Recipe(Add(kPosition + "    uavs: [{handle: history, format: Rgba32f, globally_coherent: true}]\n") + Rule("before", kReturn,
          E("name: at, opcode: ConvertFToU, result_component_type: U32, operands: [{handle: position, components: xy}]") + E("opcode: ImageWrite, operands: [{handle: history}, {capture: at}, {handle: color}]"))),
      unchanged, {{"history", history}}, {{"history", colors(4)}},
      [](const dxp::RecipeReport& report, Backend backend) {
        if (IsSpirv(backend)) Check(spirv_test::TextOf(report.output_bytes).contains("OpDecorate %history Coherent\n"), "4: the SPIR-V UAV is coherent");
        if (backend == Backend::Sm5) Check(Disassemble(report.output_bytes).contains("dcl_uav_typed_texture2d_glc"), "4: the SM5 UAV is coherent");
      }});
  rows.push_back({"4 raw UAV", "logged",
      Recipe(Add(kShown5 + "    temps: [read]\n    uavs: [{handle: raw, kind: raw}]\n") + Rule("replace", "[{opcode: store_raw, capture: itself, operands: [{any: true}, {capture: place}, {any: true}]}]",
          kItself + I("store_raw", {UavTo("raw", "x"), Capture("place"), Color("xxxx")}) + I("ld_raw", {To("read", "x"), Capture("place"), Uav("raw")}) + I("mov", {Out("shown"), From("read", "xxxx")}))),
      Recipe(Add(kShown6 + "    uavs: [{handle: raw, kind: RawBuffer, element_type: U32, is_read_write: true}]\n") + Rule("after", "[{opcode: BufferStore, operands: [{index: 2, capture: place}, {index: 4, capture: value}]}]",
          Op("BufferStore", "I32", "", {Res(1, "raw"), Of(2, "place"), None(3), Of(4, "value"), None(5), None(6), None(7), Int(8, "1")}) +
          Op("BufferLoad", "I32", "read", {Res(1, "raw"), Of(2, "place"), None(3)}) + Part("bits", "read", 0) + Op("bitcast", "F32", "a", {Of(0, "bits")}) + Show6({"a", "a", "a", "a"}))),
      Recipe(Add(kShown + kPosition + "    uavs: [{handle: raw, kind: RawBuffer}]\n") + Rule("before", kReturn,
          E("name: at, opcode: ConvertFToU, result_component_type: U32, operands: [{handle: position, components: xy}]") + E("name: index, opcode: IAdd, operands: [{opcode: IMul, operands: [{capture: at, components: y}, {constant: 4}]}, {capture: at, components: x}]") +
          E("name: place, opcode: IMul, operands: [{capture: index}, {constant: 4}]") + E("opcode: RawBufferStore, operands: [{handle: raw}, {capture: place}, {handle: color, components: x}]") + Show("{opcode: RawBufferLoad, operands: [{handle: raw}, {capture: place}]}"))),
      [](const Pixel& pixel) { return Written{pixel.color, All(pixel.color[0])}; }, {{"raw", Zeros("RawBuffer", kPixels)}}, {{"raw", colors(1)}}});
  rows.push_back({"4 structured UAV", "logged",
      Recipe(Add("    temps: [at]\n    uavs: [{handle: items, kind: structured, stride: 8}]\n") + Rule("replace", "[{opcode: store_raw, capture: itself, operands: [{any: true}, {capture: place}, {any: true}]}]",
          kItself + I("ushr", {To("at", "x"), Capture("place"), U("2")}) + I("store_structured", {UavTo("items", "xy"), From("at", "xxxx"), U("0"), Color("xyxx")}))),
      Recipe(Add("    uavs: [{handle: items, kind: StructuredBuffer, vector_width: 2, is_read_write: true}]\n") + Rule("after", "[{opcode: BufferStore, operands: [{index: 2, capture: place}]}]", Load6("c0", "1", 0) + Load6("c1", "1", 1) +
          Op("lshr", "I32", "at", {Of(0, "place"), Int(1, "2")}) + Op("BufferStore", "F32", "", {Res(1, "items"), Of(2, "at"), Int(3, "0"), Of(4, "c0"), Of(5, "c1"), None(6), None(7), Int(8, "3")}))),
      Recipe(Add(kPosition + "    uavs: [{handle: items, kind: StructuredBuffer, stride: 8}]\n") + Rule("before", kReturn,
          E("name: at, opcode: ConvertFToU, result_component_type: U32, operands: [{handle: position, components: xy}]") + E("name: index, opcode: IAdd, operands: [{opcode: IMul, operands: [{capture: at, components: y}, {constant: 4}]}, {capture: at, components: x}]") +
          E("opcode: RawBufferStore, operands: [{handle: items}, {capture: index}, {constant: 0}, {handle: color, components: xy}]"))),
      unchanged, {{"items", Zeros("StructuredBuffer", kPixels * 2, 8)}}, {{"items", colors(2)}}});

  // The counter of a UAV. SM6 recipes can't declare one, and Vulkan has none: a buffer of its own counts there.
  const auto count_all = [](const std::vector<double>&) { return std::vector<double>{static_cast<double>(kPixels)}; };
  Resource counted = Zeros("StructuredBuffer", 1, 4);
  counted.has_counter = true;
  rows.push_back({"4 counter", "logged",
      Recipe(Add("    temps: [index]\n    uavs: [{handle: counter, kind: structured, stride: 4, has_counter: true}]\n") + Rule(kLastReturn, "", I("imm_atomic_alloc", {To("index", "x"), UavTo("counter", "xyzw")}))),
      Recipe(Add("    uavs: [{handle: counter, kind: RawBuffer, element_type: U32, is_read_write: true}]\n") + Rule("before", kRet6, Op("AtomicBinOp", "I32", "index", {Res(1, "counter"), Int(2, "0"), Int(3, "0"), None(4), None(5), Int(6, "1")}))),
      Recipe(Add("    uavs: [{handle: counter, kind: RawBuffer, element_type: U32}]\n") + Rule("before", kReturn, E("name: index, opcode: AtomicIAdd, operands: [{handle: counter}, {constant: 0}, {constant: 1}]"))),
      unchanged, {{"counter", counted}}, {{"counter", count_all}}});
}

void AddInterface(std::vector<Row>& rows) {
  struct Mode {
    const char* name;
    std::array<double, 3> Fragment::*weights;
  };
  const std::array<double, 3> Fragment::*none = nullptr;
  for (const auto& [mode, weights] : {std::pair("linear", static_cast<const std::array<double, 3> Fragment::*>(&Fragment::perspective)), std::pair("linear_centroid", static_cast<const std::array<double, 3> Fragment::*>(&Fragment::perspective)),
                                      std::pair("linear_noperspective", static_cast<const std::array<double, 3> Fragment::*>(&Fragment::screen)), std::pair("constant", none)}) {
    const std::string input = std::string("semantic_name: TEXCOORD, semantic_index: 5, ");
    rows.push_back({std::string("7 input, ") + mode, "plain",
        Recipe(Add(kShown5 + "    inputs: [{handle: extra, " + input + "interpolation: " + mode + "}]\n") + Rule(kLastReturn, "", I("mov", {Out("shown"), Input("extra")}))),
        Recipe(Add(kShown6 + "    inputs: [{handle: extra, " + input + "interp_mode: " + mode + "}]\n") + Rule("before", kRet6, Load6("a", "extra", 0) + Load6("b", "extra", 1) + Load6("c", "extra", 2) + Load6("d", "extra", 3) + Show6({"a", "b", "c", "d"}))),
        Recipe(Add(kShown + "    inputs: [{handle: extra, location: 5, interp_mode: " + mode + "}]\n") + Rule("before", kReturn, Show("{handle: extra}"))),
        [weights](const Pixel& pixel) {
          const std::vector<Four> all = AllOf(ExtraOf);
          const std::span<const Four, 3> vertices(all.data() + (pixel.fragment.primitive * 3), 3);
          return Written{pixel.color * kTint, weights == nullptr ? vertices[0] : pixel.fragment.Mix(vertices, pixel.fragment.*weights)};
        }, {}, {},
        [name = std::string(mode)](const dxp::RecipeReport& report, Backend backend) {
          // Without samples a centroid is the center.
          if (name != "linear_centroid") return;
          if (IsSpirv(backend)) Check(spirv_test::TextOf(report.output_bytes).contains("OpDecorate %extra Centroid\n"), "7: the SPIR-V input is a centroid");
          if (backend == Backend::Sm5) Check(Disassemble(report.output_bytes).contains("dcl_input_ps linear centroid"), "7: the SM5 input is a centroid");
        }, "vertex_wide"});
  }
  // Where in the pixel an input is asked for, here half a pixel to the left and 7 / 16 down. With one sample the others are the center.
  // WARP takes the w of the center for all of them, so these inputs have no perspective or a w of 1.
  const auto moved = [](const Pixel& pixel) {
    const std::vector<Four> all = AllOf(ExtraOf);
    return pixel.fragment.Mix(std::span<const Four, 3>(all.data() + (pixel.fragment.primitive * 3), 3), FragmentAt(AllOf(Corner), pixel.fragment.primitive, pixel.fragment.x, pixel.fragment.y + 0.9375).screen);
  };
  const auto eval6 = [](const std::string& opcode, const std::string& input, const std::vector<std::string>& more, const std::vector<std::string>& shown = {"e0", "e1", "e2", "e3"}) {
    std::string text;
    for (int i = 0; i < 4; ++i) {
      std::vector<std::string> operands = {Int(1, input), Int(2, "0"), Int(3, std::to_string(i))};
      operands.insert(operands.end(), more.begin(), more.end());
      text += Op(opcode, "F32", std::format("e{}", i), operands);
    }
    return text + Show6(shown);
  };
  const std::string extra5 = "    inputs: [{handle: extra, semantic_name: TEXCOORD, semantic_index: 5, interpolation: linear_noperspective}]\n";
  const std::string extra6 = "    inputs: [{handle: extra, semantic_name: TEXCOORD, semantic_index: 5, interp_mode: linear_noperspective}]\n";
  const std::string extra = "    inputs: [{handle: extra, location: 5, interp_mode: linear_noperspective}]\n";
  rows.push_back({"7 an added input, off the center", "plain",
      Recipe(Add(kShown5 + extra5) + Rule(kLastReturn, "", I("eval_snapped", {Out("shown"), Input("extra"), "{type: immediate32, immediates_i32: [-8, 7, 0, 0]}"}))),
      Recipe(Add(kShown6 + extra6) + Rule("before", kRet6, eval6("EvalSnapped", "extra", {Int(4, "-8"), Int(5, "7")}))),
      Recipe(Add(kShown + extra) + Rule("before", kReturn, Show("{opcode: GLSL.InterpolateAtOffset, operands: [{handle: extra}, {constant: [-0.5, 0.4375]}]}"))),
      [=](const Pixel& pixel) { return Written{pixel.color * kTint, moved(pixel)}; }, {}, {}, {}, "vertex_wide"});
  rows.push_back({"7 the shader's input, off the center", "dithered",
      Recipe(Add(kShown5) + Rule("replace", "[{opcode: mul, capture: itself, operands: [{any: true}, {type: input, capture: color}]}]", I("eval_snapped", {Out("shown"), Capture("color"), "{type: immediate32, immediates_i32: [-8, 7, 0, 0]}"}) + kItself)),
      Recipe(Add(kShown6) + Rule("before", kRet6, eval6("EvalSnapped", "0", {Int(4, "-8"), Int(5, "7")}, {"e0", "e1", "e0", "e0"}))),
      Recipe(Add(kShown) + Rule("after", "{opcode: FMul, operands: [{input: {location: 0}, capture: color}]}", Show("{opcode: GLSL.InterpolateAtOffset, operands: [{capture: color}, {constant: [-0.5, 0.4375]}], components: xyxx}"))),
      [](const Pixel& pixel) {
        const double x = static_cast<double>(pixel.fragment.x) / kSize;
        const auto drawn = Original("dithered", pixel).target0;
        return Written{drawn, drawn ? std::optional(Four{x, (pixel.fragment.y + 0.9375) / kSize, x, x}) : std::nullopt};
      }, {}, {}, {}, "vertex_dither"});
  for (const bool centroid : {true, false}) {
    rows.push_back({centroid ? "7 an added input, at the centroid" : "7 an added input, at a sample", "plain",
        Recipe(Add(kShown5 + extra5) + Rule(kLastReturn, "", centroid ? I("eval_centroid", {Out("shown"), Input("extra")}) : I("eval_sample_index", {Out("shown"), Input("extra"), "{type: immediate32, immediates_i32: [0]}"}))),
        Recipe(Add(kShown6 + extra6) + Rule("before", kRet6, centroid ? eval6("EvalCentroid", "extra", {}) : eval6("EvalSampleIndex", "extra", {Int(4, "0")}))),
        Recipe(Add(kShown + extra) + Rule("before", kReturn, Show(centroid ? "{opcode: GLSL.InterpolateAtCentroid, operands: [{handle: extra}]}" : "{opcode: GLSL.InterpolateAtSample, operands: [{handle: extra}, {constant: 0}]}"))),
        [](const Pixel& pixel) {
          const std::vector<Four> all = AllOf(ExtraOf);
          return Written{pixel.color * kTint, pixel.fragment.Mix(std::span<const Four, 3>(all.data() + (pixel.fragment.primitive * 3), 3), pixel.fragment.screen)};
        }, {}, {}, {}, "vertex_wide"});
  }
  rows.push_back({"7 inputs with a system value", "plain",
      Recipe(Add(kShown5 + "    temps: [front]\n    inputs: [{handle: primitive, semantic_name: SV_PrimitiveID}, {handle: is_front, semantic_name: SV_IsFrontFace}, {handle: sample, semantic_name: SV_SampleIndex}]\n") + Rule(kLastReturn, "",
          I("utof", {Out("shown", "x"), Input("primitive", "xxxx")}) + I("and", {Out("shown", "y"), Input("is_front", "xxxx"), U("1065353216")}) + I("utof", {Out("shown", "z"), Input("sample", "xxxx")}) + I("mov", {Out("shown", "w"), F("1")}))),
      Recipe(Add(kShown6 + "    inputs: [{handle: primitive, semantic_name: SV_PrimitiveID}, {handle: is_front, semantic_name: SV_IsFrontFace}]\n") + Rule("before", kRet6,
          Load6("p", "primitive", 0, "I32") + Load6("f", "is_front", 0, "I32") + Op("SampleIndex", "I32", "s", {}) + Op("and", "I32", "bit", {Of(0, "f"), Int(1, "1")}) +
          Op("uitofp", "F32", "a", {Of(0, "p")}) + Op("uitofp", "F32", "b", {Of(0, "bit")}) + Op("uitofp", "F32", "c", {Of(0, "s")}) + Show6({"a", "b", "c", "1"}))),
      Recipe(Add(kShown + "    inputs: [{handle: primitive, built_in: PrimitiveId}, {handle: is_front, built_in: FrontFacing}, {handle: sample, built_in: SampleId}]\n") + Rule("before", kReturn,
          E("name: p, opcode: ConvertUToF, result_component_type: F32, operands: [{opcode: Bitcast, result_component_type: U32, operands: [{handle: primitive}]}]") + E("name: f, opcode: Select, operands: [{handle: is_front}, {constant: 1, component_type: F32}, {constant: 0}]") +
          E("name: s, opcode: ConvertUToF, result_component_type: F32, operands: [{opcode: Bitcast, result_component_type: U32, operands: [{handle: sample}]}]") + Show("{opcode: CompositeConstruct, operands: [{capture: p}, {capture: f}, {capture: s}, {constant: 1, component_type: F32}]}"))),
      [](const Pixel& pixel) { return Written{pixel.color * kTint, Four{static_cast<double>(pixel.fragment.primitive), pixel.fragment.is_front ? 1.0 : 0.0, 0.0, 1.0}}; }});

  rows.push_back({"7 the position, with w", "bare",
      Recipe(Add(kShown5 + "    inputs: [{handle: position, semantic_name: SV_Position, interpolation: linear_noperspective}]\n") + Rule(kLastReturn, "", I("mov", {Out("shown"), Input("position")}))),
      Recipe(Add(kShown6 + "    inputs: [{handle: position, semantic_name: SV_Position}]\n") + Rule("before", kRet6, Load6("a", "position", 0) + Load6("b", "position", 1) + Load6("c", "position", 2) + Load6("d", "position", 3) + Show6({"a", "b", "c", "d"}))),
      Recipe(Add(kShown + "    inputs: [{handle: position, built_in: FragCoord}]\n") + Rule("before", kReturn, Show("{opcode: CompositeConstruct, operands: [{handle: position, components: xyz}, {opcode: FDiv, operands: [{constant: 1}, {handle: position, components: w}]}]}"))),
      [](const Pixel& pixel) { return Written{pixel.color * kTint, Four{pixel.fragment.x + 0.5, pixel.fragment.y + 0.5, pixel.fragment.depth, pixel.fragment.w}}; }, {}, {}, {}, "vertex_last"});

  // The vertex shader has a recipe of its own, for an output that the pixel shader gets.
  const std::string passes = "[{handle: extra, semantic_name: TEXCOORD, semantic_index: 5}]\n";
  Row passed{"8 a vertex shader's output", "plain",
      Recipe(Add(kShown5 + "    inputs: " + passes) + Rule(kLastReturn, "", I("mov", {Out("shown"), Input("extra")}))),
      Recipe(Add(kShown6 + "    inputs: " + passes) + Rule("before", kRet6, Load6("a", "extra", 0) + Load6("b", "extra", 1) + Load6("c", "extra", 2) + Load6("d", "extra", 3) + Show6({"a", "b", "c", "d"}))),
      Recipe(Add(kShown + "    inputs: [{handle: extra, location: 5}]\n") + Rule("before", kReturn, Show("{handle: extra}"))),
      [](const Pixel& pixel) { return Written{pixel.color * kTint, All(pixel.extra[0])}; }};
  passed.vertex_recipes = {
      Recipe(Add("    update_metadata: true\n    outputs: " + passes) + Rule(kLastReturn, "", I("utof", {Out("extra"), Operand("input", "immediates_u32: [0]", "swizzle", "xxxx")}))),
      Recipe(Add("    outputs: " + passes) + Rule("before", kRet6, Load6("id", "0", 0, "I32") + Op("uitofp", "F32", "number", {Of(0, "id")}) + Store6("extra", 0, Of(4, "number")) + Store6("extra", 1, Of(4, "number")) + Store6("extra", 2, Of(4, "number")) + Store6("extra", 3, Of(4, "number")))),
      Recipe(Add("    inputs: [{handle: id, built_in: VertexIndex}]\n    outputs: [{handle: extra, location: 5}]\n") + Rule("before", kReturn, E("name: number, opcode: ConvertUToF, result_component_type: F32, operands: [{opcode: Bitcast, result_component_type: U32, operands: [{handle: id}]}]") + E("opcode: StoreOutput, operands: [{handle: extra}, {capture: number}]")))};
  rows.push_back(std::move(passed));

  rows.push_back({"8 one component of the shader's output", "plain",
      Recipe(Rule(kLastReturn, "", I("mov", {Operand("output", "immediates_u32: [0]", "mask", "w"), F("0.25")}))),
      Recipe(Rule("before", kRet6, Store6("0", 3, Flt(4, "0.25")))),
      Recipe(Add("    outputs: [{handle: target, location: 0}]\n") + Rule("before", kReturn, E("opcode: StoreOutput, operands: [{handle: target, components: w}, {constant: 0.25}]"))),
      [](const Pixel& pixel) {
        Four color = pixel.color * kTint;
        color[3] = 0.25;
        return Written{color};
      }});
  rows.push_back({"8 depth", "plain", "",
      Recipe(Add("    outputs: [{handle: depth, semantic_name: SV_Depth}]\n") + Rule("before", kRet6, Load6("c3", "1", 3) + Store6("depth", 0, Of(4, "c3")))),
      Recipe(Add("    inputs: [" + kColor + "]\n    outputs: [{handle: depth, built_in: FragDepth}]\n") + Rule("before", kReturn, E("opcode: StoreOutput, operands: [{handle: depth}, {handle: color, components: w}]"))),
      [](const Pixel& pixel) { return Written{pixel.color * kTint, std::nullopt, pixel.color[3]}; }, {}, {}, {}, "vertex", "a pixel shader only gets SV_Target (docs/sm5_recipe_schema.md)"});
}

void AddBindings(std::vector<Row>& rows) {
  // The shader has t0, t2, t3, s0 and b0, and in SPIR-V the bindings 0, 1, 2, 3 and 5. SM6 takes the first free space.
  struct Free {
    std::string name;
    std::string more;
    std::map<std::string, std::array<uint32_t, 2>> places;  ///< In D3D and in SPIR-V.
  };
  // The second field doesn't fit into the first 16 bytes.
  const Resource grid = Texture("Texture2D", 4, 4);
  for (const Free& free : {Free{"9 the lowest free binding", "", {{"grid", {1, 4}}, {"nearest", {1, 7}}, {"settings", {1, 6}}}},
                           Free{"9 the highest free binding", ", reverse_bind: true", {{"grid", {127, 127}}, {"nearest", {15, 125}}, {"settings", {14, 126}}}}}) {
    const std::string cbuffer = "    cbuffers: [{handle: settings" + free.more + ", fields: [{name: gain, type: F32, width: 2}, {name: scale, type: F32, width: 3}]}]\n";
    const std::string others = "    samplers: [{handle: nearest" + free.more + "}]\n" + cbuffer;
    const bool reversed = !free.more.empty();
    rows.push_back({free.name, "graded",
        Recipe(Add(kShown5 + "    temps: [read]\n    textures: [{handle: grid, dimension: texture2d" + free.more + "}]\n" + others) + Rule(kLastReturn, "",
            I("sample_l", {To("read", "xyzw"), F("0.4, 0.6, 0, 0"), Tex("grid"), Samp("nearest"), F("0")}) + I("mov", {Out("shown", "w"), From("read", "wwww")}) + I("mul", {Out("shown", "xyz"), From("read"), "{type: constant_buffer, handle: {name: settings, field: scale}}"}))),
        reversed ? "" : Recipe(Add(kShown6 + "    textures: [{handle: grid, kind: Texture2D}]\n" + others) + Rule("before", kRet6,
            Op("SampleLevel", "F32", "read", {Res(1, "grid"), Res(2, "nearest"), Flt(3, "0.4"), Flt(4, "0.6"), None(5), None(6), Int(7, "0"), Int(8, "0"), None(9), Flt(10, "0")}) +
            Part("r0", "read", 0) + Part("r1", "read", 1) + Part("r2", "read", 2) + Part("r3", "read", 3) + E("name: s0, cbuffer_field: {handle: settings, field: scale, component: 0}") + E("name: s1, cbuffer_field: {handle: settings, field: scale, component: 1}") + E("name: s2, cbuffer_field: {handle: settings, field: scale, component: 2}") +
            Op("fmul", "F32", "a", {Of(0, "r0"), Of(1, "s0")}) + Op("fmul", "F32", "b", {Of(0, "r1"), Of(1, "s1")}) + Op("fmul", "F32", "c", {Of(0, "r2"), Of(1, "s2")}) + Show6({"a", "b", "c", "r3"}))),
        Recipe(Add(kShown + "    textures: [{handle: grid" + free.more + "}]\n" + others) + Rule("before", kReturn,
            E("name: read, opcode: ImageSampleExplicitLod, operands: [{handle: grid}, {handle: nearest}, {constant: [0.4, 0.6]}, {constant: 0}]") +
            Show("{opcode: CompositeConstruct, operands: [{opcode: FMul, operands: [{capture: read, components: xyz}, {cbuffer_field: {handle: settings, field: scale}}]}, {capture: read, components: w}]}"))),
        [=](const Pixel& pixel) { return Written{Original("graded", pixel).target0, Sampled(grid, {0.4, 0.6}) * Four{2.0, 3.0, 4.0, 1.0}}; },
        {{"grid", grid}, {"nearest", kSampler}, {"settings", Constants({Bits(9), Bits(9), 0, 0, Bits(2), Bits(3), Bits(4), 0})}}, {},
        [free](const dxp::RecipeReport& report, Backend backend) {
          for (const auto& [handle, places] : free.places) {
            const dxp::ResourceBinding& binding = report.new_bindings.at(handle);
            const Place place = backend == Backend::Sm6 ? Place{0, 1} : Place{places[IsSpirv(backend) ? 1 : 0], 0};
            Check(binding.register_index == place.index && binding.space == place.space, std::format("{}, {}: '{}' is at {}, space {}", free.name, NameOf(backend), handle, binding.register_index, binding.space));
          }
        }, "vertex", "", reversed ? "SM6 recipes have no reverse_bind" : ""});
  }
}

void AddEmits(std::vector<Row>& rows) {
  // A hash of the pixel: multiply, shift, mix and take bits out.
  const auto hash = [](const Pixel& pixel) {
    const auto x = static_cast<uint32_t>(pixel.fragment.x) + 1;
    const auto y = static_cast<uint32_t>(pixel.fragment.y) + 1;
    uint32_t mixed = (x * 747796405U) + (y * 2891336453U);
    mixed = ((mixed >> 7) ^ mixed) * 277803737U;
    const uint32_t bits = (mixed >> 5) & 1023;
    return Four{bits / 1023.0, std::sin(pixel.color[0]), static_cast<double>(std::popcount(mixed)), std::exp2(pixel.color[1])};
  };
  rows.push_back({"10 arithmetic", "logged",
      Recipe(Add(kShown5 + "    temps: [at, mixed, part]\n") + Rule(kLastReturn, "",
          I("ftou", {To("at", "xy"), Operand("input", "immediates_u32: [0]", "swizzle", "xyxx")}) + I("iadd", {To("at", "xy"), From("at"), U("1, 1, 0, 0")}) +
          I("imad", {To("mixed", "x"), From("at", "xxxx"), U("747796405"), U("0")}) + I("imad", {To("part", "x"), From("at", "yyyy"), U("2891336453"), U("0")}) + I("iadd", {To("mixed", "x"), From("mixed", "xxxx"), From("part", "xxxx")}) +
          I("ushr", {To("part", "x"), From("mixed", "xxxx"), U("7")}) + I("xor", {To("mixed", "x"), From("mixed", "xxxx"), From("part", "xxxx")}) + I("imad", {To("mixed", "x"), From("mixed", "xxxx"), U("277803737"), U("0")}) +
          I("ubfe", {To("part", "x"), U("10"), U("5"), From("mixed", "xxxx")}) + I("utof", {To("part", "x"), From("part", "xxxx")}) + I("div", {Out("shown", "x"), From("part", "xxxx"), F("1023")}) +
          I("sincos", {Out("shown", "y"), To("part", "x"), Color("xxxx")}) + I("countbits", {To("part", "x"), From("mixed", "xxxx")}) + I("utof", {Out("shown", "z"), From("part", "xxxx")}) + I("exp", {Out("shown", "w"), Color("yyyy")}))),
      Recipe(Add(kShown6) + Rule("before", kRet6, Color6() + Load6("p0", "0", 0) + Load6("p1", "0", 1) + Op("fptoui", "I32", "x0", {Of(0, "p0")}) + Op("fptoui", "I32", "y0", {Of(0, "p1")}) +
          Op("add", "I32", "x", {Of(0, "x0"), Int(1, "1")}) + Op("add", "I32", "y", {Of(0, "y0"), Int(1, "1")}) + Op("mul", "I32", "m0", {Of(0, "x"), Int(1, "747796405")}) + Op("mul", "I32", "m1", {Of(0, "y"), Int(1, "2891336453")}) + Op("add", "I32", "m2", {Of(0, "m0"), Of(1, "m1")}) +
          Op("lshr", "I32", "m3", {Of(0, "m2"), Int(1, "7")}) + Op("xor", "I32", "m4", {Of(0, "m2"), Of(1, "m3")}) + Op("mul", "I32", "mixed", {Of(0, "m4"), Int(1, "277803737")}) +
          Op("Ubfe", "I32", "b0", {Int(1, "10"), Int(2, "5"), Of(3, "mixed")}) + Op("uitofp", "F32", "b1", {Of(0, "b0")}) + Op("fdiv", "F32", "a", {Of(0, "b1"), Flt(1, "1023")}) +
          Op("Sin", "F32", "b", {Of(1, "c0")}) + Op("Countbits", "I32", "n", {Of(1, "mixed")}) + Op("uitofp", "F32", "c", {Of(0, "n")}) + Op("Exp", "F32", "d", {Of(1, "c1")}) + Show6({"a", "b", "c", "d"}))),
      Recipe(Add(kShown + "    inputs: [" + kColor + ", {handle: position, built_in: FragCoord}]\n") + Rule("before", kReturn,
          E("name: at, opcode: IAdd, operands: [{opcode: ConvertFToU, result_component_type: U32, operands: [{handle: position, components: xy}]}, {constant: 1}]") +
          E("name: sum, opcode: IAdd, operands: [{opcode: IMul, operands: [{capture: at, components: x}, {constant: 747796405}]}, {opcode: IMul, operands: [{capture: at, components: y}, {constant: 2891336453}]}]") +
          E("name: mixed, opcode: IMul, operands: [{opcode: BitwiseXor, operands: [{opcode: ShiftRightLogical, operands: [{capture: sum}, {constant: 7}]}, {capture: sum}]}, {constant: 277803737}]") +
          E("name: part, opcode: FDiv, operands: [{opcode: ConvertUToF, result_component_type: F32, operands: [{opcode: BitFieldUExtract, operands: [{capture: mixed}, {constant: 5}, {constant: 10}]}]}, {constant: 1023}]") +
          E("name: bits, opcode: ConvertUToF, result_component_type: F32, operands: [{opcode: Bitcast, result_component_type: U32, operands: [{opcode: BitCount, operands: [{capture: mixed}]}]}]") +
          Show("{opcode: CompositeConstruct, operands: [{capture: part}, {opcode: GLSL.Sin, operands: [{handle: color, components: x}]}, {capture: bits}, {opcode: GLSL.Exp2, operands: [{handle: color, components: y}]}]}"))),
      [=](const Pixel& pixel) { return Written{pixel.color, hash(pixel)}; }});

  // The sum over all pixels, the highest index, and the last pixel that writes only what isn't there yet.
  rows.push_back({"10 atomics and a barrier", "logged",
      Recipe(Add("    temps: [index]\n    uavs: [{handle: totals, kind: raw}]\n") + Rule("replace", "[{opcode: store_raw, capture: itself, operands: [{any: true}, {capture: place}, {any: true}]}]",
          kItself + I("ushr", {To("index", "x"), Capture("place"), U("2")}) + I("atomic_iadd", {UavTo("totals", "x"), U("0"), From("index", "xxxx")}) +
          I("atomic_umax", {UavTo("totals", "x"), U("4"), From("index", "xxxx")}) + I("atomic_cmp_store", {UavTo("totals", "x"), U("8"), U("0"), U("77")}))),
      Recipe(Add("    uavs: [{handle: totals, kind: RawBuffer, element_type: U32, is_read_write: true}]\n") + Rule("after", "[{opcode: BufferStore, operands: [{index: 2, capture: place}]}]",
          Op("lshr", "I32", "index", {Of(0, "place"), Int(1, "2")}) + Op("AtomicBinOp", "I32", "old0", {Res(1, "totals"), Int(2, "0"), Int(3, "0"), None(4), None(5), Of(6, "index")}) + Op("Barrier", "", "", {Int(1, "2")}) +
          Op("AtomicBinOp", "I32", "old1", {Res(1, "totals"), Int(2, "7"), Int(3, "4"), None(4), None(5), Of(6, "index")}) + Op("AtomicCompareExchange", "I32", "old2", {Res(1, "totals"), Int(2, "8"), None(3), None(4), Int(5, "0"), Int(6, "77")}))),
      Recipe(Add("    inputs: [{handle: position, built_in: FragCoord}]\n    uavs: [{handle: totals, kind: RawBuffer, element_type: U32}]\n") + Rule("before", kReturn,
          E("name: at, opcode: ConvertFToU, result_component_type: U32, operands: [{handle: position, components: xy}]") + E("name: index, opcode: IAdd, operands: [{opcode: IMul, operands: [{capture: at, components: y}, {constant: 4}]}, {capture: at, components: x}]") +
          E("opcode: AtomicIAdd, operands: [{handle: totals}, {constant: 0}, {capture: index}]") + E("opcode: MemoryBarrier, operands: [{constant: 1}, {constant: 2120}]") + E("opcode: AtomicUMax, operands: [{handle: totals}, {constant: 4}, {capture: index}]") + E("opcode: AtomicCompareExchange, operands: [{handle: totals}, {constant: 8}, {constant: 77}, {constant: 0}]"))),
      [](const Pixel& pixel) { return Written{pixel.color}; }, {{"totals", Zeros("RawBuffer", 3)}},
      {{"totals", [](const std::vector<double>&) { return std::vector<double>{120.0, 15.0, 77.0}; }}}});

  // How many lanes a wave has differs, so the sum is divided by it.
  rows.push_back({"10 a sum over the wave", "plain", "",
      Recipe(Add(kShown6) + Rule("before", kRet6, Op("WaveActiveOp", "F32", "sum", {Flt(1, "3"), Int(2, "0"), Int(3, "0")}) + Op("WaveActiveOp", "F32", "lanes", {Flt(1, "1"), Int(2, "0"), Int(3, "0")}) + Op("fdiv", "F32", "a", {Of(0, "sum"), Of(1, "lanes")}) + Show6({"a", "a", "a", "a"}))),
      Recipe(Add(kShown) + Rule("before", kReturn, E("name: sum, opcode: GroupNonUniformFAdd, group_operation: reduce, operands: [{constant: 3, component_type: F32}]") + E("name: lanes, opcode: GroupNonUniformFAdd, group_operation: reduce, operands: [{constant: 1, component_type: F32}]") + Show("{opcode: FDiv, operands: [{capture: sum}, {capture: lanes}]}"))),
      [](const Pixel& pixel) { return Written{pixel.color * kTint, All(3.0)}; }, {}, {},
      [](const dxp::RecipeReport& report, Backend backend) {
        if (backend == Backend::Spirv16) Check(report.added_capabilities == std::vector<std::string>{"GroupNonUniform", "GroupNonUniformArithmetic"} || std::ranges::contains(report.added_capabilities, "GroupNonUniformArithmetic"), "10: the report has the wave's capability");
      }, "vertex", "SM5 has no waves", "", {}, "SPIR-V 1.3"});
}

void AddMatching(std::vector<Row>& rows) {
  const auto without_grade = [](const Pixel& pixel) {
    const Bindings own = OwnOf("graded", Backend::Sm5);
    const Four scene = Sampled(own.at("scene").resource, {(pixel.fragment.x + 0.5) / kSize, (pixel.fragment.y + 0.5) / kSize});
    return Written{Four{scene[0], scene[1], scene[2], 1.0} + (Four{13.0, 14.0, 15.0, 0.0} * kOffset)};
  };
  const auto graded6 = [](const std::string& what) {
    // The parts of the result are captured before, and get the coordinate instead.
    return Recipe(Rule("replace", "[{opcode: SampleLevel, operands: [{index: 1, kind: resource, " + what + "}, {index: 3, capture: u}, {index: 4, capture: v}, {index: 5, capture: w}]}, {opcode: extractvalue, capture: r}, {opcode: extractvalue, capture: g}, {opcode: extractvalue, capture: b}, {opcode: extractvalue, capture: a}]",
        Op("fadd", "F32", "r1", {Of(0, "u"), Flt(1, "0")}, ", replace_captured: r") + Op("fadd", "F32", "g1", {Of(0, "v"), Flt(1, "0")}, ", replace_captured: g") + Op("fadd", "F32", "b1", {Of(0, "w"), Flt(1, "0")}, ", replace_captured: b") + Op("FMax", "F32", "a1", {Of(1, "u"), Flt(2, "1000")}, ", replace_captured: a")));
  };
  const auto graded = [](const std::string& what) {
    return Recipe(Rule("replace", "{opcode: ImageSampleExplicitLod, capture: graded, operands: [{resource: {" + what + "}}, {capture: at}]}", E("opcode: CompositeConstruct, operands: [{capture: at}, {constant: 1000, component_type: F32}], replace_captured: graded")));
  };
  const auto expected = [=](const Pixel& pixel) {
    Written written = without_grade(pixel);
    (*written.target0)[3] = 1000.0;
    return written;
  };
  rows.push_back({"11 match a texture's kind", "graded",
      Recipe(Rule("replace", "[{opcode: sample_l, operands: [{capture: graded}, {capture: at}, {type: resource, decl: {dimension: texture3d}}]}]",
          I("mov", {Capture("graded"), Capture("at")}) + I("mov", {Operand("temp", "capture: graded", "mask", "w"), F("1000")}))),
      graded6("resource_class: SRV, resource_kind: Texture3D"), graded("resource_class: SRV, resource_kind: Texture3D"), expected});
  rows.push_back({"11 match a resource's name", "graded", "", graded6("resource_name: grade"), graded("resource_name: grade"), expected, {}, {}, {}, "vertex", "SM5 recipes match the declaration, which has no name"});
  rows.push_back({"11 match a part of a name", "graded", "", graded6("resource_name_like: '^gr.de$'"), graded("resource_name_like: '^gr.de$'"), expected, {}, {}, {}, "vertex", "SM5 recipes match the declaration, which has no name"});
  rows.push_back({"11 match a buffer's stride", "graded",
      "", "", Recipe(Rule("replace", "{opcode: FMul, capture: lit, operands: [{resource: {resource_kind: StructuredBuffer, stride: 12}}]}", E("opcode: FMul, operands: [{capture: lit}, {constant: 0}], replace_captured: lit"))),
      [](const Pixel& pixel) {
        const Bindings own = OwnOf("graded", Backend::Sm5);
        const Four scene = Sampled(own.at("scene").resource, {(pixel.fragment.x + 0.5) / kSize, (pixel.fragment.y + 0.5) / kSize});
        return Written{Sampled(own.at("grade").resource, {scene[0], scene[1], scene[2]})};
      }, {}, {}, {}, "vertex", "the stride of the shader's own buffers isn't read (DeclarationIndex.hpp)", "SM6 recipes don't match a stride"});
}

void AddReport(std::vector<Row>& rows) {
  // What a recipe finds out without a change. SM5 and SM6 name it with `export_as`, SPIR-V by the capture.
  const auto find5 = [](const std::string& name, const std::string& match) { return Rule("none", match, "", "find_" + name); };
  Row row{"12 what the report has", "graded",
      Recipe(find5("sample", "[{opcode: sample_l, operands: [{any: true}, {any: true}, {type: resource, decl: {dimension: texture3d}, export_as: lut}, {type: sampler, export_as: samp}]}]") +
          find5("load", "[{opcode: ld_structured, operands: [{any: true}, {any: true}, {any: true}, {type: resource, export_as: items}]}]") + find5("tint", "[{opcode: mul, operands: [{any: true}, {any: true}, {type: constant_buffer, export_as: settings}]}]") +
          find5("place", "[{opcode: mul, operands: [{any: true}, {type: input, export_as: place}, {type: immediate32, export_as: scale}]}]")),
      Recipe(find5("sample", "[{opcode: SampleLevel, operands: [{index: 1, kind: resource, resource_kind: Texture3D, capture: lut_, export_as: lut}, {index: 2, kind: resource, capture: samp_, export_as: samp}]}]") +
          find5("load", "[{opcode: BufferLoad, operands: [{index: 1, kind: resource, capture: items_, export_as: items}]}]") + find5("tint", "[{opcode: CBufferLoadLegacy, operands: [{index: 1, kind: resource, capture: settings_, export_as: settings}]}]") +
          find5("place", "[{opcode: fmul, operands: [{index: 1, kind: constant, capture: scale_, export_as: scale}]}]")),
      Recipe(find5("sample", "{opcode: ImageSampleExplicitLod, operands: [{resource: {resource_kind: Texture3D}, capture: lut}]}") + find5("sampler", "{opcode: ImageSampleExplicitLod, operands: [{resource: {resource_class: Sampler}, capture: samp}]}") +
          find5("tint", "{opcode: FMul, operands: [{resource: {resource_kind: StructuredBuffer}, capture: items}, {resource: {resource_class: CBuffer}, capture: settings}]}") +
          find5("place", "{opcode: FMul, operands: [{input: {built_in: FragCoord}, capture: place}, {constant: 0.25, capture: scale}]}")),
      nullptr};
  row.check = [](const dxp::RecipeReport& report, Backend backend) {
    const std::string what = std::string("12, ") + NameOf(backend) + ": ";
    // A vector or one number for all of it.
    const auto scale = report.immediate_values.find("scale");
    Check(scale != report.immediate_values.end() && scale->second.raw_values.at(0) == Bits(0.25) && scale->second.type == dxp::ComponentType::F32, what + "the constant");
    for (const char* name : {"lut", "samp", "items", "settings"}) {
      if (!report.resource_usage.contains(name)) return Check(false, what + name + " is there");
    }
    if (backend == Backend::Sm6) return;  // SM6 only has the names, not what is behind them.
    const auto is = [&](const char* name, dxp::BindingClass binding_class, uint32_t place5, uint32_t place) {
      const dxp::ResourceUsage& usage = report.resource_usage.at(name);
      Check(usage.binding_class == binding_class && usage.register_index == (IsSpirv(backend) ? place : place5) && usage.space == 0, what + name + " has its class and place");
      return usage;
    };
    const dxp::ResourceUsage lut = is("lut", dxp::BindingClass::Texture, 2, 2);
    Check(lut.dimension == dxp::ResourceDimension::Texture3D && lut.return_type == dxp::ResourceReturnType::Float, what + "the texture's type");
    Check(lut.accessed_components == 0b1111, what + "a sample has all components of the texture");
    Check(is("samp", dxp::BindingClass::Sampler, 0, 3).accessed_components.none(), what + "the sampler has no components");
    const dxp::ResourceUsage items = is("items", dxp::BindingClass::Texture, 3, 5);
    Check(items.dimension == dxp::ResourceDimension::StructuredBuffer, what + "the buffer's type");
    Check(items.accessed_components == 0b0111, what + "the numbers of the buffer");
    if (IsSpirv(backend)) Check(items.structure_stride == 12, what + "the buffer's stride");  // SM5 gives 0.
    Check(is("settings", dxp::BindingClass::CBuffer, 0, 0).accessed_components == 0b0111, what + "the components of the cbuffer");
    const dxp::ResourceUsage place = is("place", dxp::BindingClass::Input, 0, 0);
    Check(place.accessed_components == 0b0011 && place.semantic == dxp::SignatureSemantic::Position, what + "the input's semantic and components");
    Check(place.interpolation == dxp::InterpolationMode::LinearNoperspective, what + "the position's interpolation");
  };
  rows.push_back(std::move(row));

  Row input{"12 an input's interpolation", "plain", Recipe(find5("color", "[{opcode: mul, operands: [{any: true}, {type: input, export_as: color}]}]")), "",
      Recipe(find5("color", "{opcode: FMul, operands: [{input: {location: 0}, capture: color}]}")), nullptr};
  input.sm6_reason = "SM6 recipes export resources and constants";
  input.check = [](const dxp::RecipeReport& report, Backend backend) {
    const auto color = report.resource_usage.find("color");
    Check(color != report.resource_usage.end() && color->second.binding_class == dxp::BindingClass::Input && color->second.interpolation == dxp::InterpolationMode::Linear && color->second.accessed_components == 0b1111, std::string("12, ") + NameOf(backend) + ": the input is linear");
  };
  rows.push_back(std::move(input));
}

void AddDithering(std::vector<Row>& rows) {
  // The change of a real recipe, for a game's dithering that makes patterns: a texture of noise that differs in each frame
  // instead of the shader's own pattern of 16 levels. It needs a texture, a cbuffer and the pixel's position.
  Resource noise = {.kind = "Texture2DArray", .size = {4, 2, 2}, .components = 1};
  for (uint32_t i = 0; i < 16; ++i) noise.words.push_back(Bits((((i * 7) % 16) + 0.5) / 16.0));
  // Not a name of another row: an SM6 cbuffer would get the layout of the first one with its name.
  const std::string cbuffer = "    cbuffers: [{handle: dithering, fields: [{name: strength, type: F32, default: 1}, {name: frame_index, type: U32}]}]\n";
  Row row{"the port of a dithering fix", "dithered",
      Recipe(Add("    update_metadata: true\n    inputs: [{handle: position, semantic_name: SV_Position, interpolation: linear_noperspective}]\n    temps: [at, read]\n    textures: [{handle: noise, dimension: texture2darray}]\n" + cbuffer) +
          Rule("replace", "[{opcode: round_ne, operands: [{any: true}, {capture: levels}]}, {opcode: ftou}, {opcode: uge, operands: [{capture: is_cut}, {any: true}, {any: true}]}]",
              I("ftou", {To("at", "xy"), Input("position", "xyxx")}) + I("mov", {To("at", "z"), "{type: constant_buffer, handle: {name: dithering, field: frame_index}}"}) + I("and", {To("at", "xyz"), From("at"), U("3, 1, 1, 0")}) + I("mov", {To("at", "w"), U("0")}) +
              I("ld", {To("read", "x"), From("at"), Tex("noise")}) + I("mul", {To("read", "x"), From("read", "xxxx"), F("16")}) + I("ge", {Capture("is_cut"), From("read", "xxxx"), Capture("levels")}))),
      // SM6 can't emit a comparison: the difference, rounded up, is 1 where the pixel stays.
      Recipe(Add("    inputs: [{handle: position, semantic_name: SV_Position}]\n    textures: [{handle: noise, kind: Texture2DArray}]\n" + cbuffer) +
          Rule("replace", "[{opcode: Round_ne, operands: [{index: 1, capture: levels}]}, {opcode: fptoui}, {opcode: icmp, capture: stays}]",
              Load6("p0", "position", 0) + Load6("p1", "position", 1) + Op("fptoui", "I32", "x0", {Of(0, "p0")}) + Op("fptoui", "I32", "y0", {Of(0, "p1")}) + Op("and", "I32", "x", {Of(0, "x0"), Int(1, "3")}) + Op("and", "I32", "y", {Of(0, "y0"), Int(1, "1")}) +
              E("name: frame, cbuffer_field: {handle: dithering, field: frame_index}") + Op("and", "I32", "layer", {Of(0, "frame"), Int(1, "1")}) + Op("TextureLoad", "F32", "read", {Res(1, "noise"), Int(2, "0"), Of(3, "x"), Of(4, "y"), Of(5, "layer"), None(6), None(7), None(8)}) +
              Part("level", "read", 0) + Op("fdiv", "F32", "opacity", {Of(0, "levels"), Flt(1, "16")}) + Op("fsub", "F32", "left", {Of(0, "opacity"), Of(1, "level")}) + Op("Round_pi", "F32", "up", {Of(1, "left")}) + Op("FMax", "F32", "limited", {Of(1, "up"), Flt(2, "0")}) +
              Op("fptoui", "I32", "whole", {Of(0, "limited")}) + Op("trunc", "I1", "stays_now", {Of(0, "whole")}, ", replace_captured: stays"))),
      Recipe(Add("    inputs: [{handle: position, built_in: FragCoord}]\n    textures: [{handle: noise, kind: Texture2DArray}]\n" + cbuffer) +
          Rule("replace", "{opcode: UGreaterThanEqual, capture: is_cut, operands: [{}, {opcode: ConvertFToU, operands: [{opcode: GLSL.RoundEven, operands: [{capture: levels}]}]}]}",
              E("name: at, opcode: BitwiseAnd, operands: [{opcode: ConvertFToU, result_component_type: U32, operands: [{handle: position, components: xy}]}, {constant: [3, 1]}]") + E("name: layer, opcode: BitwiseAnd, operands: [{cbuffer_field: {handle: dithering, field: frame_index}}, {constant: 1}]") +
              E("name: read, opcode: ImageFetch, operands: [{handle: noise}, {opcode: CompositeConstruct, operands: [{capture: at}, {capture: layer}]}, {constant: 0}]") +
              E("opcode: FOrdGreaterThanEqual, operands: [{opcode: FMul, operands: [{capture: read, components: x}, {constant: 16}]}, {capture: levels}], replace_captured: is_cut"))),
      [=](const Pixel& pixel) {
        const double level = noise.Number((((1 * 2) + (pixel.fragment.y & 1)) * 4) + (pixel.fragment.x & 3), 0);
        return Written{level >= (pixel.fragment.x + 0.5) / kSize ? std::nullopt : std::optional(kDithered)};
      },
      {{"noise", noise}, {"dithering", Constants({Bits(1), 7})}}, {}, {}, "vertex_dither"};
  rows.push_back(std::move(row));
}
// clang-format on

// ── Running a row ───────────────────────────────────────────────────────────

struct Shaders {
  std::filesystem::path folder;

  Bytes Read(const std::string& entry, bool is_vertex, Backend backend) const {
    const std::string stage = is_vertex ? "vs" : "ps";
    const std::string names[] = {stage + "_5_0.cso", stage + "_6_0.cso", "1_0.spv", "1_6.spv"};
    const std::filesystem::path path = folder / (entry + "." + names[static_cast<size_t>(backend)]);
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("there is no " + path.string());
    return {std::istreambuf_iterator<char>(file), {}};
  }
};

std::expected<dxp::RecipeReport, std::string> Patch(const std::string& yaml, const Bytes& shader, Backend backend) {
  const auto run = [&](const auto& recipe) -> std::expected<dxp::RecipeReport, std::string> {
    if (!recipe) return std::unexpected("parse: " + recipe.error());
    return recipe->Execute(shader);
  };
  if (backend == Backend::Sm5) return run(dxp::sm5::Recipe::ParseFromText(yaml));
  if (backend == Backend::Sm6) return run(dxp::sm6::Recipe::ParseFromText(yaml));
  return run(dxp::spirv::Recipe::ParseFromText(yaml));
}

bool AreClose(const Four& a, const Four& b) { return std::ranges::equal(a, b, spirv_test::IsClose); }
std::string TextOf(const Four& four) { return std::format("({:.5g} {:.5g} {:.5g} {:.5g})", four[0], four[1], four[2], four[3]); }

std::vector<Pixel> Pixels() {
  const std::vector<Four> colors = AllOf(ColorOf);
  const std::vector<Four> extras = AllOf(ExtraOf);
  std::vector<Pixel> pixels;
  for (const Fragment& fragment : Rasterize(AllOf(Corner))) {
    const size_t first = fragment.primitive * 3;
    pixels.push_back({fragment, fragment.Mix(std::span<const Four, 3>(colors.data() + first, 3), fragment.perspective), fragment.Mix(std::span<const Four, 3>(extras.data() + first, 3), fragment.perspective)});
  }
  return pixels;
}

/// @brief What is wrong with the numbers, empty when nothing is.
std::string Compare(const Drawn& drawn, const Row& row, const Bindings& bindings, bool is_original, uint32_t targets) {
  for (const Pixel& pixel : Pixels()) {
    Written wanted = is_original ? Original(row.shader, pixel) : row.expected(pixel);
    if (is_original && wanted.target0) wanted.depth = pixel.fragment.depth;
    const std::optional<Four> both[] = {wanted.target0, wanted.target1};
    for (uint32_t target = 0; target < targets; ++target) {
      const Four number = both[target].value_or(All(kEmpty));
      const Four got = drawn.targets[target].at(pixel.Index());
      if (!AreClose(got, number)) return std::format("target {} at {}, {} is {}, not {}", target, pixel.fragment.x, pixel.fragment.y, TextOf(got), TextOf(number));
    }
    if (wanted.depth && !spirv_test::IsClose(drawn.depth.at(pixel.Index()), *wanted.depth)) return std::format("the depth at {}, {} is {}, not {}", pixel.fragment.x, pixel.fragment.y, drawn.depth[pixel.Index()], *wanted.depth);
  }
  if (is_original) return {};
  for (const auto& [name, expected] : row.buffers) {
    const Resource& resource = bindings.at(name).resource;
    const auto numbers_of = [&](const std::vector<uint32_t>& words) {
      std::vector<double> numbers;
      for (const uint32_t word : words) numbers.push_back(resource.is_float || !(name == "totals" || name == "counter") ? std::bit_cast<float>(word) : static_cast<double>(word));
      return numbers;
    };
    const auto counter = drawn.counters.find(name);
    const std::vector<double> got = counter != drawn.counters.end() ? std::vector<double>{static_cast<double>(counter->second)} : numbers_of(drawn.uavs.at(name));
    const std::vector<double> wanted = expected(numbers_of(resource.words));
    if (!std::ranges::equal(got, wanted, spirv_test::IsClose)) {
      std::string text;
      for (size_t i = 0; i < got.size() && i < wanted.size(); ++i) text += std::format(" {:.5g}/{:.5g}", got[i], wanted[i]);
      return "the buffer '" + name + "' has other numbers:" + text;
    }
  }
  return {};
}

class Table {
 public:
  explicit Table(const std::filesystem::path& folder) : shaders_{folder} {
    if (!warp_.Exists()) std::cout << "No D3D12 device (WARP) here, SM5 and SM6 are only patched\n";
  }

  void Run(const Row& row) {
    for (const Backend backend : kBackends) {
      const std::string what = std::format("{}, {}", row.name, NameOf(backend));
      const std::string& recipe = backend == Backend::Sm5 ? row.sm5 : backend == Backend::Sm6 ? row.sm6
                                                                                              : row.spirv;
      const std::string& reason = backend == Backend::Sm5 ? row.sm5_reason : row.sm6_reason;
      if (recipe.empty()) {
        Check(!IsSpirv(backend) && !reason.empty(), what + ": there is a recipe or a reason");
        continue;
      }
      try {
        RunOn(row, backend, recipe, what);
      } catch (const std::exception& error) {
        Check(false, what + ": " + error.what());
        warp_ = {};  // It can be lost.
      }
    }
  }

 private:
  Drawn Draw(const Bytes& vertex, const Bytes& pixel, const Bindings& bindings, Backend backend, uint32_t targets) { return IsSpirv(backend) ? DrawSpirv(vertex, pixel, bindings) : warp_.Draw(vertex, pixel, bindings, targets); }

  void RunOn(const Row& row, Backend backend, const std::string& recipe, const std::string& what) {
    const Bytes shader = shaders_.Read(row.shader, false, backend);
    Bytes vertex = shaders_.Read(row.vertex, true, backend);
    const auto report = Patch(recipe, shader, backend);
    if (backend == Backend::Spirv10 && !row.spirv10_error.empty()) {
      Check(!report && report.error().contains(row.spirv10_error), what + ": the error has '" + row.spirv10_error + "', not " + (report ? "none" : report.error()));
      return;
    }
    if (!report) return Check(false, what + ": " + report.error());
    Check(report->modified == (row.expected != nullptr), what + ": it is reported whether the shader changes");
    if (row.check) row.check(*report, backend);
    if (!row.expected) return;

    Bindings bindings = OwnOf(row.shader, backend);
    const bool can_draw = IsSpirv(backend) || warp_.Exists();
    if (IsSpirv(backend)) {
      CheckValid(shader, what + ", before");
      CheckValid(report->output_bytes, what);
    }
    if (!can_draw) return;
    const std::string before = Compare(Draw(vertex, shader, bindings, backend, 1), row, bindings, true, 1);
    Check(before.empty(), what + ", before: " + before);

    for (const auto& [handle, resource] : row.added) {
      const auto binding = report->new_bindings.find(handle);
      if (binding == report->new_bindings.end()) return Check(false, what + ": the report has '" + handle + "'");
      bindings[handle] = {resource, {binding->second.register_index, binding->second.space}};
      // Only SM5 has the counter of a UAV, a buffer of its own is a raw one.
      if (resource.has_counter && backend != Backend::Sm5) bindings[handle].resource = Zeros("RawBuffer", 1);
    }
    if (!row.vertex_recipes.empty()) {
      auto patched = Patch(row.vertex_recipes.at(std::min<size_t>(static_cast<size_t>(backend), 2)), vertex, backend);
      if (!patched) return Check(false, what + ", the vertex shader: " + patched.error());
      vertex = std::move(patched->output_bytes);
      if (IsSpirv(backend)) CheckValid(vertex, what + ", the vertex shader");
    }
    const Drawn drawn = Draw(vertex, report->output_bytes, bindings, backend, 2);
    const std::string after = Compare(drawn, row, bindings, false, 2);
    Check(after.empty(), what + ": " + after);
    if (row.buffers.empty()) Check(!Compare(drawn, row, bindings, true, 2).empty(), what + ": the recipe changes some numbers");
  }

  Shaders shaders_;
  Warp warp_;
};

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: spirv_parity_test <tests/shaders/parity>\n";
    return 1;
  }
  std::vector<Row> rows;
  AddPlaces(rows);
  AddWithoutResult(rows);
  AddTextures(rows);
  AddBuffers(rows);
  AddInterface(rows);
  AddBindings(rows);
  AddEmits(rows);
  AddMatching(rows);
  AddReport(rows);
  AddDithering(rows);
  Table table(argv[1]);
  for (const Row& row : rows) table.Run(row);
  if (spirv_test::failures == 0) std::cout << rows.size() << " abilities give the same numbers\n";
  return spirv_test::failures == 0 ? 0 : 1;
}
