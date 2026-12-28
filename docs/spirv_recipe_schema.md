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
| `add_resource` | Declares textures, UAVs, buffers, samplers, inputs and outputs for later rules |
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
| `rule.match` | one instruction, with patterns for its operands |
| `rule.emit` | optional list of values to make; at least one needs `replace_captured` or an effect |

### Names of instructions

`op` is the name of a SPIR-V instruction without its `Op` (`FMul`,
`ImageSampleImplicitLod`), or `GLSL.` and the name of a function of
GLSL.std.450 (`GLSL.Exp2`). Some names stand for what compilers use for the same:

| op | operands | matches | emits |
|---|---|---|---|
| `saturate` | value | `FClamp`/`NClamp` to 0 and 1, and both orders of min and max | `GLSL.NClamp`: as in D3D, NaN becomes 0 |
| `mad` | a, b, c | `Fma`, and `FAdd` of an `FMul` | `FMul` and `FAdd` |
| `constant` | none | any constant, as an operand only | - |

`FMul` also matches `VectorTimesScalar`.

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

### `emit`

Each entry, and each operand, is one of `op`, `function`, `capture`, `constant` or
`resource`.

- `capture` is a captured value or the `name` of an earlier entry.
- Operands need the same type; constants get it from the others. `type` is only for
  conversions (`ConvertFToU`, `Bitcast`, ...), which need it, and for constants
  that aren't an operand.
- Numbers and vectors can be mixed: a number is used for every component.
- `components: zyx` takes these components of the value, also of an `op` or a `function`.
- `resource` with `field` reads a field of an added cbuffer, without one it is an
  added input. `function` calls a declared one, with `operands` for its parameters.
- Most instructions that calculate a number from numbers can be emitted, and these:

| op | operands |
|---|---|
| `CompositeConstruct` | 2 to 4 numbers or vectors, for a vector of all of their components |
| `ImageSampleImplicitLod` | an added texture, an added sampler, the coordinate. Pixel shaders only |
| `ImageSampleExplicitLod` | the same and the mip level |
| `ImageFetch` | an added texture, the coordinate and the mip level, as integers |

  Reads of a texture have 4 components. A layer is the last component of the coordinate.
- Some instructions have an effect, and no result. They can only be an entry of `emit`,
  without `name` and `replace_captured`, and a rule with one doesn't have to replace
  anything. They always stay in the shader, with what they use:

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
| `textures` | what is only read: `kind`, `element_type` (`F32` by default, `U32`, `I32`), `stride` |
| `uavs` | the same, and `format`, `globally_coherent` |
| `cbuffers` | `fields` (required), `type`, `size`: as in [resource declarations](resource_declarations.md#cbuffer-fields) |
| `samplers` | |
| `inputs` | `built_in`, or `location` with `component`, `comp_type`, `vector_size`, `interp_mode` |
| `outputs` | the same without `interp_mode` |

- The step only declares. Emits of later rules read textures, cbuffers and inputs so far.
- `handle` is the name for later steps, and also the variable's `OpName`.
- With `required: false` the step leaves out what can't be added, with a warning.

### Bindings

Textures, UAVs, cbuffers and samplers have a `handle`, `set` (0 by default), `binding`
and [`meta`](resource_declarations.md). `set`, `binding` and `binding_limit` can be the
name of an `env` variable.

- Without a `binding` it is the lowest free one of the set. With `reverse_bind: true` it is
  the highest free one below `binding_limit` (128 by default). An array takes one binding.
- Free means that this module doesn't use it. Other stages of the pipeline, and the game's
  set layout, can: a set that the game doesn't have is the safe place. A high binding
  can cost memory, as a layout may have room for all below it.
- Vulkan has one set of numbers for all kinds. A binding that is another kind of
  resource in the module is an error. Two variables of the same kind can share one, but
  not one that DXP has chosen.
- The host adds the bindings to the pipeline layout. `RecipeReport::new_bindings` has
  them: `register_index` is the binding, `space` the set.

### Textures and UAVs

`kind` has the names of SM6 recipes, `Texture2D` by default:

| kind | texture | UAV |
|---|---|---|
| `Texture1D`, `Texture1DArray` | sampled image | storage image |
| `Texture2D`, `Texture2DArray`, `Texture3D` | sampled image | storage image |
| `Texture2DMS`, `Texture2DMSArray` | sampled image | storage image |
| `TextureCube`, `TextureCubeArray` | sampled image | none, use a `Texture2DArray` of the faces |
| `TypedBuffer` | uniform texel buffer | storage texel buffer |
| `RawBuffer` | storage buffer, `NonWritable` | storage buffer |
| `StructuredBuffer`, with `stride` | storage buffer, `NonWritable` | storage buffer |

```yaml
textures:
  - { handle: lights, set: added_set, kind: StructuredBuffer, stride: 48 }
uavs:
  - { handle: history, set: added_set, format: Rgba16f, globally_coherent: true }
  - { handle: exposure, set: added_set, kind: RawBuffer, element_type: U32 }
```

- A UAV that isn't a raw or structured buffer needs a `format`: the name of the
  specification, like `Rgba16f`, `R11fG11fB10f` or `R32ui`. The view that the host binds
  has to have this format. `element_type` has to fit: `U32` for `...ui`, `I32` for `...i`,
  `F32` for the others.
- `format: Unknown` works with any format of the view, but needs the features
  `shaderStorageImageReadWithoutFormat` and `shaderStorageImageWriteWithoutFormat`.
- `stride` is a multiple of 4 up to 2048. Buffers consist of 32 bit numbers.
- Storage buffers get the form that the module uses, or else the one of its version, so
  they never need an extension.
- `globally_coherent` is the `Coherent` decoration. A module with the Vulkan memory model
  (DXVK 3) can't have it: its reads and writes say it themselves.
- There is no counter of a UAV as in D3D. Add a buffer of your own for it,
  `{handle: counter, kind: RawBuffer, element_type: U32}` in `uavs`, and count with `AtomicIAdd`.

Two features don't show in the module's capabilities, so the host has to know about them:
a pixel shader with a UAV needs `fragmentStoresAndAtomics`, and a vertex shader
`vertexPipelineStoresAndAtomics`.

### Inputs and outputs

```yaml
inputs:
  - { handle: position, built_in: FragCoord }
  - { handle: motion, location: 5, vector_size: 3, interp_mode: linear_noperspective }
outputs:
  - { handle: velocity, location: 1, vector_size: 2 }
  - { handle: depth, built_in: FragDepth }
```

| stage | `built_in` of an input | of an output |
|---|---|---|
| vertex | `VertexIndex`, `InstanceIndex` | `Position`, `Layer`, `ViewportIndex` |
| pixel | `FragCoord`, `FrontFacing`, `PrimitiveId`, `SampleId`, `SampleMask`, `Layer`, `ViewportIndex` | `FragDepth`, `SampleMask` |
| compute | `WorkgroupId`, `LocalInvocationId`, `GlobalInvocationId`, `LocalInvocationIndex`, `NumWorkgroups` | |

- What the shader has already is used, also a member of a block like `gl_PerVertex`.
- A `location` can be added to vertex and pixel shaders. `component` is the first one (0 by
  default), `vector_size` is 1 to 4 (by default the rest of the location) and `comp_type`
  is `F32` (default), `U32` or `I32`. The shader's own one gives those that aren't written.
- A location that something else uses is an error, and so are pixel shader outputs of
  different types at one location.
- `interp_mode` has the names of [SM6 recipes](sm6_recipe_schema.md), for pixel shaders.
  Integers are always `constant`.
- The stage before has to write an added input, and the render pass needs an attachment for
  an added output. DXP sees one module and can't check that.
- `SampleId`, and an `interp_mode` with `sample`, make the shader run once per sample.
- `FragDepth` also adds the execution mode `DepthReplacing`, so the depth test comes after the
  shader. It is an error with `EarlyFragmentTests`.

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
