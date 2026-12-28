# SPIR-V YAML Recipe Schema

JSON Schema companion: [spirv_recipe_schema.json](spirv_recipe_schema.json)

> The JSON schema is **generated** from the glaze meta that defines the parser
> surface (`tools/gen_schema.cpp`, run via the `schema_sync` ctest) and is the
> **authoritative field reference**. This page covers semantics, constraints and
> worked examples. When the YAML surface changes, regenerate with `gen_schema`
> and update this page to match.

SPIR-V recipes are specific to `dxp::spirv`: modules of Vulkan games, and those
that DXVK or vkd3d-proton make from D3D shaders. They are available in x64 and
x86 builds.

A SPIR-V recipe can't be a copy of an SM5 or SM6 one. A saturate flag or `mad`
doesn't exist there, and each compiler writes the same HLSL in another way: DXC
clamps a whole vector, DXVK one component at a time, glslang goes through
variables. So a pattern describes a calculation, not a sequence of instructions.

## Recipe Structure

`version`, `env`, `meta` and `steps` are as in
[SM6 recipes](sm6_recipe_schema.md#recipe-structure), and so are the
[common step fields](sm6_recipe_schema.md#common-step-fields) `name`,
`condition` and `required`.

| kind | Purpose |
|---|---|
| `apply_rule` | Matches a calculation and rewrites it, or only captures values without `emit` |
| `add_resource` | Declares textures, uniform buffers, samplers and built-in inputs that later rules can read |
| `declare_function` | Names a calculation that later rules can emit |
| `check_shader_version` | Matches when the module has the SPIR-V version `major`.`minor` |
| `check_opcode_count` | Counts the instructions named in `opcodes` |
| `check_resource_count` | Counts descriptors: `textures` (combined ones too), `samplers`, `cbuffers`, `uavs`, `total`. An array counts once |

[Conditions](sm6_recipe_schema.md#conditions) use the results of earlier steps,
for example `condition: {is: count.FMul}`.

## `apply_rule`

```yaml
version: 1
steps:
  - kind: apply_rule
    name: gamma
    match_mode: match_all
    rule:
      match:
        op: GLSL.Pow
        capture: encoded
        operands: [{ capture: color }, { constant: 2.2 }]
      emit:
        - { name: scaled, op: FMul, operands: [{ capture: color }, { constant: 0.5 }] }
        - { op: GLSL.Pow, operands: [{ capture: scaled }, { constant: 2.4 }], replace_captured: encoded }
```

| field | meaning |
|---|---|
| `match_mode` | `first` (default), `last` or `match_all`, in the order of the module |
| `rewrite_mode` | `none`, `replace` (default), `before` or `after`, see [places](#places) |
| `rule.match` | one instruction, with patterns for its operands. `feeds` and `entry_point` say which ones count |
| `rule.emit` | optional list of values to make; at least one needs `replace_captured` or an effect |

### Names of instructions

`op` is the name of a SPIR-V instruction without its `Op` (`FMul`,
`ImageSampleImplicitLod`), or `GLSL.` and the name of a function of
GLSL.std.450 (`GLSL.Exp2`). Some names stand for what compilers use for the same:

| op | operands | matches | emits |
|---|---|---|---|
| `saturate` | value | `FClamp`/`NClamp` to 0 and 1, and both orders of min and max | `GLSL.NClamp`: as in D3D, NaN becomes 0 |
| `mad` | a, b, c | `Fma`, and `FAdd` of an `FMul` | `FMul` and `FAdd` |
| `ftoi`, `ftou` | a float | `ConvertFToS`, `ConvertFToU` | the same, clamped to the range as in D3D. NaN becomes 0 |
| `udiv`, `umod` | a, b, unsigned | `UDiv`, `UMod` | the same, and ~0 for b = 0 as in D3D |
| `constant` | none | any constant, as an operand only | - |

`FMul` also matches `VectorTimesScalar`. The other instructions of D3D and their names in
SPIR-V, with the differences: [Arithmetic of SM5 and DXIL](spirv_arithmetic.md).

### Patterns

| key | meaning |
|---|---|
| `op` | what calculates the value; without it any value fits |
| `operands` | patterns for the first operands, the others are ignored. Two that can change places (`FMul`, `FAdd`, ...) match either way |
| `constant` | a number, the name of an `env` variable, or a list of 1 to 4 of them, one for each component. Compared at the precision of the module's type |
| `resource` | what a descriptor has, see below |
| `capture` | names the value, for `emit` and for later steps. A captured constant is reported in `RecipeReport::immediate_values`, one of a descriptor in `resource_usage` |
| `match_capture` | the value has to be the one captured before, by an earlier operand or step |

A value is followed to where it is calculated, component by component: through
copies, vectors that are taken apart and put together, and local variables with
one possible value. Such instructions can't be matched themselves. All components
of a matched instruction have to match.

Function calls are followed too, as glslang and DXVK 2 leave them in: from a call to
what the function returns, and from a parameter to what the call passes, also
through a pointer. What a function writes to a parameter or to a variable of the
module isn't, and neither are different values from several `return`s, except on
the way to an output (`feeds`).

- A rule that matches in any call of a function counts once, and changes the function.
- One that needs what a certain call passes matches for this call only. The new value
  is then calculated after the call and used instead of its result, so the function
  stays as it is for the others. When the rule needs a value that only the function
  has, that's an error.
- With `feeds` such a value may be in the function: it gets to the output next to the
  function's own result.

`resource: {set: 0, binding: 14}` fits a texture, a sampler, or a value of a buffer.
For a value of a buffer `offset` says where it is, in bytes: a number, or a list with
one for each component. It follows the decorations of the module, so it's the same
as in D3D and doesn't depend on how the compiler splits the buffer into members:

```yaml
match:
  op: FMul
  operands:
    - { op: ImageSampleImplicitLod, operands: [{ resource: { set: 0, binding: 3 } }] }
    - { resource: { set: 0, binding: 0, offset: [16, 20, 24] }, capture: tint } # cb0[1].xyz
```

### `feeds`

`feeds: {output: 0, components: xyz}` matches only what gets into this output of a
pixel shader without another calculation in between. Branches are allowed: the
value may be one of several that reach the output. `output` is a location (0 by
default), `components` some of `xyzw` (all by default).

With `feeds` only the way to these components changes. Other uses of the value,
in the shader or in other components, keep the old one:

```yaml
rule:
  match:
    op: saturate
    capture: clamped
    operands: [{ capture: color }]
    feeds: { output: 0, components: xyz }
  emit:
    - { capture: color, replace_captured: clamped }
```

This removes the clamp of the color and keeps that of alpha, also where one
instruction clamps both. Only the capture of the matched instruction can be
replaced then.

### Places

| `rewrite_mode` | what happens |
|---|---|
| `none` | nothing is emitted, the rule only finds and captures |
| `replace` | a new value goes where it can replace the old one: DXP looks for a place that has everything it needs. Instructions with an effect go right after the matched one, or take its place when it has no result |
| `before` | everything goes right before the matched instruction |
| `after` | everything goes right after it |

The matched instruction can be one without a result: a `Store`, an `ImageWrite`, `Kill`,
`Return`. Its operands can be matched and captured as usual, the instruction can't.

```yaml
- kind: apply_rule
  name: at_the_end
  match_mode: match_all
  rewrite_mode: before
  rule:
    match: { op: Return, entry_point: true }
    emit: [{ op: Nop }]
```

- `entry_point: true` in `match` only takes instructions of the function that the shader
  starts and ends in, `false` only those of the functions it calls. A `Return` of a called
  function isn't the end of the shader, so with `before` it is an error to match one
  without saying which. A shader can have several `Return`s. `Kill` ends it too.
- The entries of `emit` stay in order, and no access to memory gets between them and the
  matched instruction. A rule with `before` or `after`, or with an effect, is never moved:
  when something it needs isn't known there, that's an error.
- What is put into a function runs in all of its calls. A rule that needs what a certain
  call passes has to match in all of them, with `match_all`, and then changes the function
  once. Otherwise it is an error.
- With `replace`, a matched instruction without a result is taken out when no entry has
  `replace_captured`: `emit: [{ op: Nop }]` removes a store. With `replace_captured` it
  stays and gets the new value, and effects next to that need `before` or `after`.
  One that has both a result and an effect (an atomic, a call) always stays.
- With `before` or `after`, a value that is also used earlier can't be replaced.
- Nothing can go before a `Label`, `Phi` or `Variable`, as a block begins with them.
  After one it goes behind all of them. Nothing can go after an instruction that ends a
  block, or between a merge and its branch; `before` the branch goes before the merge.
  The end of a block can't be replaced.
- Compilers order calculations differently. A store or the end of the shader is a better
  place for an effect than a calculation.
- There is no `insert_index`, `replace_range`, `range_start_offset` or `range_end_offset`:
  a pattern is one instruction and the calculation behind it, not a sequence. `before` and
  `after` mean that instruction, the last one of the calculation.

### `emit`

Each entry, and each operand, is one of `op`, `function`, `capture`, `constant` or
`resource`.

- `capture` is a captured value or the `name` of an earlier entry.
- Operands need the same type; constants get it from the others. `type` is only for
  conversions (`ConvertFToU`, `UConvert`, `Bitcast`, ...), which need it, and for constants
  that aren't an operand. A type that isn't 32 bit has to be in the module already.
- Numbers and vectors can be mixed: a number is used for every component.
- `components: zyx` takes these components of the value, also of an `op` or a `function`.
- `resource` with `field` reads a field of an added cbuffer, without one it is an
  added input. `function` calls a declared one, with `operands` for its parameters.
- The instructions of [this table](spirv_arithmetic.md) can be emitted. One with two results gives
  both as a value: `components: x` is the first, `y` the second. For example the high half of a
  product:

```yaml
emit:
  - { name: product, op: UMulExtended, operands: [{ capture: a }, { constant: 3435973837 }] }
  - { op: ShiftRightLogical, operands: [{ capture: product, components: y }, { constant: 2 }], replace_captured: quotient }
```

  Derivatives (`DPdxFine`, ...) are for pixel shaders only. These can be emitted too:

| op | operands |
|---|---|
| `CompositeConstruct` | 2 to 4 numbers or vectors, for a vector of all of their components |
| `ImageSampleImplicitLod` | an added texture, an added sampler, the coordinate. Pixel shaders only |
| `ImageSampleExplicitLod` | the same and the mip level |
| `ImageFetch` | an added texture, the coordinate and the mip level, as integers |

  Reads of a texture have 4 components. A layer is the last component of the coordinate.
- Some instructions have an effect, and no result. They can only be an entry of `emit`,
  without `name` and `replace_captured`, and a rule with one doesn't have to replace
  anything. They run at the matched instruction ([places](#places)) and always stay in the shader, with what they use:

| op | operands |
|---|---|
| `Nop` | none. It does nothing, but shows where a rule matches |

- `replace_captured` names a capture of this rule. Without `feeds`, everything that
  uses it gets the new value, except the instructions of the match itself. It has
  to be the whole result of one instruction.

What nothing uses anymore is removed after the rule. The other instructions
aren't changed.

### Errors

A rule without a match isn't an error, see `required`. `Execute` returns an error,
and no module, when a rule matches and can't be applied: for example when types
don't fit, or when a captured value isn't calculated on every way to the place
where it is needed. A broken or cut module is an error too.

DXP doesn't run a validator over the result. Use `spirv-val` when writing a recipe.

## `add_resource`

```yaml
version: 1
env:
  added_set: 7
steps:
  - kind: add_resource
    name: add_lut
    textures:
      - { handle: lut, set: added_set, binding: 45, kind: Texture3D }
    samplers:
      - { handle: linear_clamp, set: added_set, binding: 33 }
    cbuffers:
      - handle: settings
        set: added_set
        binding: 13
        type: Settings
        fields:
          - { name: strength, type: F32, default: 1 }
          - { name: tint, type: F32, width: 3 }
    inputs:
      - { handle: position, built_in: FragCoord }
  - kind: apply_rule
    name: grade
    rule:
      match: { op: saturate, capture: clamped, feeds: { output: 0, components: xyz } }
      emit:
        - { name: graded, op: ImageSampleExplicitLod, operands: [{ resource: lut }, { resource: linear_clamp }, { capture: clamped, components: xyz }, { constant: 0 }] }
        - { name: tinted, op: FMul, operands: [{ capture: graded, components: xyz }, { resource: settings, field: tint }] }
        - { op: CompositeConstruct, operands: [{ capture: tinted }, { capture: clamped, components: w }], replace_captured: clamped }
```

| list | fields |
|---|---|
| `textures` | `kind` (`Texture2D` by default, `Texture2DArray`, `Texture3D`, `TextureCube`), `element_type` (`F32` by default, `U32`, `I32`) |
| `cbuffers` | `fields` (required), `type`, `size`: as in [resource declarations](resource_declarations.md#cbuffer-fields) |
| `samplers` | |
| `inputs` | `built_in`: `FragCoord`, `FrontFacing` (pixel shaders), `VertexIndex`, `InstanceIndex` (vertex shaders), `WorkgroupId`, `LocalInvocationId`, `GlobalInvocationId` (compute shaders). One that the shader has already is used |

- Textures, cbuffers and samplers have a `handle`, `set` (0 by default), `binding`
  (required, as a free one can't be known: the pipeline layout is the host's) and
  [`meta`](resource_declarations.md). `set` and `binding` can be the name of an `env` variable.
- The handle is also the variable's `OpName`.
- Vulkan has one set of numbers for all kinds. A binding that is another kind of
  resource in the module is an error, two variables of the same kind can share one.
- The host adds the bindings to the pipeline layout. `RecipeReport::new_bindings` has
  them: `register_index` is the binding, `space` the set.
- With `required: false` the step leaves out what can't be added, with a warning.

## `declare_function`

```yaml
- kind: declare_function
  name: blend
  params: [a, b, factor]
  emit:
    - { name: rest, op: FSub, operands: [{ constant: 1 }, { capture: factor }] }
    - { name: first, op: FMul, operands: [{ capture: a }, { capture: rest }] }
  return: { op: mad, operands: [{ capture: b }, { capture: factor }, { capture: first }] }
```

`emit: [{function: blend, operands: [{capture: x}, {capture: y}, {constant: 0.5, type: F32}], ...}]`
calls it. The parameters are the only captures the function has, and they have no
type: its instructions are made where it is called, so the same function works on
numbers and vectors. It can call functions that are declared before it.

A function can have instructions with an effect in its `emit`, without a `name`. Then
`return` is optional, and a function without it is called like such an instruction.

## C++

```cpp
#include <dxp/spirv/Recipe.hpp>

const auto recipe = dxp::spirv::Recipe::ParseFromFile("unclamp.recipe.yml");
const auto report = recipe->Execute(module_bytes);  // std::span<const uint8_t>
if (report && report->modified) UseModule(report->output_bytes);
```

A changed module can need more than the game's. `RecipeReport::added_capabilities`
and `added_extensions` have what it declares and the input doesn't, by the names of
the specification (`Geometry`, `SPV_KHR_storage_buffer_storage_class`). The host
checks that the device has the features and extensions for them enabled before it
uses the module. `dxp spirv patch` prints them.
