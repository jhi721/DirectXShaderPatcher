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
| `check_resource_count` | Counts descriptors by their [class](#resources): `textures` (SRVs), `samplers`, `cbuffers`, `uavs`, `total`. An array counts once, a combined image and sampler only as a texture. `thread_groups` is always 0 |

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
        opcode: GLSL.Pow
        capture: encoded
        operands: [{ capture: color }, { constant: 2.2 }]
      emit:
        - { name: scaled, opcode: FMul, operands: [{ capture: color }, { constant: 0.5 }] }
        - { opcode: GLSL.Pow, operands: [{ capture: scaled }, { constant: 2.4 }], replace_captured: encoded }
```

| field | meaning |
|---|---|
| `match_mode` | `first` (default), `last` or `match_all`, in the order of the module |
| `rewrite_mode` | `none`, `replace` (default), `before` or `after`, see [places](#places) |
| `rule.name` | optional. Later conditions can ask by it whether the rule matched, like by the step's name: `condition: {is: gamma}` |
| `rule.match` | one instruction, with patterns for its operands. `feeds` and `entry_point` say which ones count |
| `rule.emit` | optional list of values to make; at least one needs `replace_captured` or an effect |

### Names of instructions

`opcode` is the name of a SPIR-V instruction without its `Op` (`FMul`,
`ImageSampleImplicitLod`), or `GLSL.` and the name of a function of
GLSL.std.450 (`GLSL.Exp2`). Some names stand for what compilers use for the same:

| opcode | operands | matches | emits |
|---|---|---|---|
| `saturate` | value | `FClamp`/`NClamp` to 0 and 1, and both orders of min and max | `GLSL.NClamp`: as in D3D, NaN becomes 0 |
| `mad` | a, b, c | `Fma`, and `FAdd` of an `FMul` | `FMul` and `FAdd` |
| `ftoi`, `ftou` | a float | `ConvertFToS`, `ConvertFToU` | the same, clamped to the range as in D3D. NaN becomes 0 |
| `udiv`, `umod` | a, b, unsigned | `UDiv`, `UMod` | the same, and ~0 for b = 0 as in D3D |
| `constant` | none | any constant, as an operand only | - |

`FMul` also matches `VectorTimesScalar`. The other instructions of D3D and their names in
SPIR-V, with the differences: [Arithmetic of SM5 and DXIL](spirv_arithmetic.md) and
[resource instructions](spirv_resources.md).

### Patterns

| key | meaning |
|---|---|
| `opcode` | what calculates the value; without it any value fits |
| `operands` | patterns for the first operands, the others are ignored. Two that can change places (`FMul`, `FAdd`, ...) match either way |
| `group_operation` | which values of its [wave](spirv_arithmetic.md#waves-and-quads) the `opcode` takes: `reduce`, `inclusive_scan` or `exclusive_scan`. Without it any matches. The scope isn't an operand of a pattern |
| `extract` | `{indices: [0]}` or `{indices: [1]}`: only this result of an `opcode` that has [two](#two-results) |
| `constant` | a number, the name of an `env` variable, or a list of 1 to 4 of them, one for each component. Compared at the precision of the module's type |
| `resource` | what a descriptor has, or a pointer to it, see [resources](#resources) |
| `input`, `output` | an input or output of the shader, or a pointer to it, see [inputs and outputs](#inputs-and-outputs) |
| `capture` | names the value, for `emit` and for later steps. A captured constant is reported in `RecipeReport::immediate_values`, one of a descriptor, an input or an output in `resource_usage`, see [exports](#exports) |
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

### Two results

`IAddCarry`, `ISubBorrow`, `UMulExtended`, `SMulExtended`, `GLSL.ModfStruct` and
`GLSL.FrexpStruct` have two results. `extract` says which one a pattern is about, with
the index in the structure they are in. Without it both match. In `match` the capture is
this result alone, so it can be replaced and the other one stays:

```yaml
match: { opcode: UMulExtended, extract: { indices: [1] }, capture: high, operands: [{ capture: a }, { constant: 3435973837 }] }
emit: [{ opcode: ShiftRightLogical, operands: [{ capture: high }, { constant: 2 }], replace_captured: high }]
```

A rule with an operand captured for each result can replace both.

### Resources

`resource` fits a texture, a sampler, a value of a buffer, or a pointer to one of
them (what `Store` writes to). All fields that are given have to fit:

| field | meaning |
|---|---|
| `set`, `binding` | the place of the descriptor, see below for what it means to leave them out |
| `offset` | for a value of a buffer, where it is in bytes: a number, or a list with one for each component |
| `resource_class` | `SRV`, `UAV`, `CBuffer` or `Sampler` |
| `resource_kind` | `Texture1D`, `Texture2D`, `Texture2DMS`, `Texture3D`, `TextureCube`, their arrays (`Texture2DArray`, ...), `TypedBuffer`, `RawBuffer`, `StructuredBuffer`, `CBuffer`, `Sampler` |
| `element_type` | what an image has: `F32`, `U32`, `I32`, `U64`, `I64` |
| `stride` | of a structured buffer, in bytes |
| `resource_name` | the variable's name, or that of a buffer's type |
| `resource_name_like` | a regular expression that fits a part of one of these names (POSIX extended, as in SM6) |

`offset` follows the decorations of the module, so it's the same as in D3D and
doesn't depend on how the compiler splits the buffer into members:

```yaml
match:
  opcode: FMul
  operands:
    - { opcode: ImageSampleImplicitLod, operands: [{ resource: { set: 0, binding: 3 } }] }
    - { resource: { set: 0, binding: 0, offset: [16, 20, 24] }, capture: tint } # cb0[1].xyz
```

The fields after `offset` find a resource whose binding isn't known, or differs
between shaders:

```yaml
match:
  opcode: ImageSampleExplicitLod
  capture: graded
  operands: [{ resource: { resource_kind: Texture3D, element_type: F32 }, capture: lut }]
```

**Without `set` or `binding`.** With one of the fields after `offset`, a `set` or
`binding` that is left out can be any. Without them it is 0: `resource: {binding: 3}`
is set 0, and `resource: {}` set 0 and binding 0.

**Classes.** They are those of D3D. Vulkan has no class, so it comes from the
declaration:

| class | descriptors |
|---|---|
| `SRV` | sampled images, uniform texel buffers, input attachments (they have no kind), and storage buffers that can only be read: `NonWritable` on the variable or on all of its members |
| `UAV` | storage images, storage texel buffers, the other storage buffers |
| `CBuffer` | uniform buffers |
| `Sampler` | samplers |

A storage image stays a `UAV` with `NonWritable` too.

**Combined image samplers.** GLSL and DXVK 2 have one descriptor for a texture and
its sampler. A pattern for either finds it: its class is `SRV` and `Sampler`, its kind
that of the texture and `Sampler`. It is exported and counted as a texture. Where a
module puts a separate texture and sampler together (`OpSampledImage`), a pattern with
the class or kind `Sampler` finds the sampler, and any other the texture. A pattern
that has only a place always finds the texture. A fetch has no sampler.

**Buffers.** A storage buffer of `uint` with a stride of 4 is a `RawBuffer`. A pattern
for a `StructuredBuffer` finds it too, because the module doesn't tell: DXC writes
`ByteAddressBuffer` and `StructuredBuffer<uint>` alike, and DXVK 2 all of them. The
stride of the original is lost then, and `stride` is 4. Other storage buffers are a
`StructuredBuffer`. They have a `stride` if they are one array and nothing else.

**Names.** They come from `OpName`. Release builds often have none, and a pattern with
a name fits nothing there.

### Inputs and outputs

`input` and `output` fit the shader's own. A pattern with one of them can only have
`capture` and `match_capture` besides. All fields can be left out:

| field | meaning |
|---|---|
| `location` | the number that connects it to the other stage, the vertex buffer or the render target. In a matrix or an array each column or element has its own |
| `built_in` | the specification's name, as `FragCoord`. A member of `gl_PerVertex` is found too. Either this or `location` |
| `components` | some of `xyzw`: one for all components, or one for each. They count from the start of the location. For a pointer all have to be behind it |
| `interp_mode` | of a pixel shader's input with a location, or of a built-in as in [Exports](#exports): `constant` (flat), `linear`, `linear_centroid`, `linear_noperspective`, `linear_noperspective_centroid`, `linear_sample`, `linear_noperspective_sample` |

An output is mostly the pointer of a `Store`:

```yaml
match:
  opcode: Store
  operands: [{ output: { built_in: Position } }, { capture: position }]
```

| D3D semantic | `built_in` |
|---|---|
| `SV_Position` | `Position`, as a pixel shader's input `FragCoord`. Its `w` is 1 / w of the vertex shader's position, D3D's is w |
| `SV_VertexID`, `SV_InstanceID` | `VertexIndex`, `InstanceIndex`. They include the first vertex and instance of the draw, D3D's don't: a compiler may subtract `BaseVertex` and `BaseInstance` |
| `SV_IsFrontFace` | `FrontFacing` |
| `SV_SampleIndex` | `SampleId` |
| `SV_PrimitiveID` | `PrimitiveId` |
| `SV_RenderTargetArrayIndex`, `SV_ViewportArrayIndex` | `Layer`, `ViewportIndex` |
| `SV_ClipDistance`, `SV_CullDistance` | `ClipDistance`, `CullDistance` |
| `SV_Depth` | `FragDepth` |
| `SV_Target`n | none, it is `location` n |
| `SV_DispatchThreadID`, `SV_GroupID`, `SV_GroupThreadID`, `SV_GroupIndex` | `GlobalInvocationId`, `WorkgroupId`, `LocalInvocationId`, `LocalInvocationIndex` |

- D3D's other semantics have no place in the module. The compiler gives them locations.
- The vertex of a geometry or tessellation shader's input isn't compared.
- What is behind an index that isn't constant isn't known: a member of `gl_in[i]` is
  found by nothing but `input: {}`.
- The second source of dual source blending has no `location`, as it shares the first's.

### Exports

A captured descriptor, input or output is reported in `RecipeReport::resource_usage`:

| field | descriptors | inputs and outputs |
|---|---|---|
| `binding_class` | `Texture`, `Uav`, `CBuffer`, `Sampler`, by the classes above | `Input`, `Output` |
| `register_index`, `space` | binding and set | location (0 for a built-in) and 0 |
| `dimension` | of textures and storage buffers | - |
| `return_type` | of images. `UNorm` and `SNorm` only for storage images that declare their format, a sampled one is `Float` | - |
| `structure_stride` | of a `StructuredBuffer`, when it's known | - |
| `accessed_components` | what D3D's instruction would select, see below | which components |
| `semantic` | - | of a built-in that D3D has a semantic for |
| `built_in` | - | the specification's name |
| `interpolation` | - | of a pixel shader's input with a location, and of a built-in that D3D has one for, see below |

`accessed_components` is as in SM5's report, the swizzle or mask of the operand:

| captured | components |
|---|---|
| a number of a cbuffer | which numbers of its 16 byte register |
| a texture or a storage image | all four, though the shader may use less. `x` with a comparison (not of a gather) and for the number of samples, `xy` for `ImageQueryLod` |
| numbers of a storage buffer | which ones, counted from the lowest that is captured |
| the pointer of a `Load` or `Store` | as many as it reads or writes, from `x` |
| a storage buffer in `ArrayLength` | all four |
| a sampler, and what an atomic changes | none |

`interpolation` of a built-in is what D3D declares: `linear_noperspective` for
`FragCoord`, `constant` for `PrimitiveId`, `FrontFacing`, `SampleId`, `Layer` and
`ViewportIndex`, `linear` for `ClipDistance` and `CullDistance`, unless the module
decorates it with another one. The other built-ins have none.

There is no `export_as` as in SM5: a `capture` is exported by its own name.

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
    opcode: saturate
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
    match: { opcode: Return, entry_point: true }
    emit: [{ opcode: Nop }]
```

- `entry_point: true` in `match` only takes instructions of the function that the shader
  starts and ends in, `false` only those of the functions it calls. A `Return` of a called
  function isn't the end of the shader, so with `before` it is an error to match one
  without saying which. A shader can have several `Return`s. `Kill` ends it too.
- The entries of `emit` stay in order, and no access to memory gets between them and the
  matched instruction. A rule with `before` or `after`, or with an effect, is never moved:
  when something it needs isn't known there, that's an error.
- An instruction of a group (`GroupNonUniform*`) calculates from the invocations that run it at the same
  time. So it also stays at the matched instruction, with `replace` too.
- What is put into a function runs in all of its calls. A rule that needs what a certain
  call passes has to match in all of them, with `match_all`, and then changes the function
  once. Otherwise it is an error.
- With `replace`, a matched instruction without a result is taken out when no entry has
  `replace_captured`: `emit: [{ opcode: Nop }]` removes a store. With `replace_captured` it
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

Each entry, and each operand, is one of `opcode`, `function`, `capture`,
`constant`, `handle` or `cbuffer_field`.

- `capture` is a captured value or the `name` of an earlier entry.
- Operands need the same type; constants get it from the others. `result_component_type`
  is only for conversions (`ConvertFToU`, `UConvert`, `Bitcast`, ...), which need it, and
  `component_type` for constants that aren't an operand. A type that isn't 32 bit has to be in the module already.
- Numbers and vectors can be mixed: a number is used for every component.
- `components: zyx` takes these components of the value, also of an `opcode` or a `function`.
- `cbuffer_field: {handle: settings, field: gain}` reads a whole field of an added cbuffer,
  `handle` is an added input, and as an operand a texture, a sampler or a buffer. `function` calls a declared one, with `operands` for its parameters.
- The instructions of [this table](spirv_arithmetic.md) can be emitted. One with two results gives
  both as a value: `components: x` is the first, `y` the second. For example the high half of a
  product:

```yaml
emit:
  - { name: product, opcode: UMulExtended, operands: [{ capture: a }, { constant: 3435973837 }] }
  - { opcode: ShiftRightLogical, operands: [{ capture: product, components: y }, { constant: 2 }], replace_captured: quotient }
```

  Derivatives (`DPdxFine`, ...) are for pixel shaders only. An instruction of a
  [wave](spirv_arithmetic.md#waves-and-quads) that reduces or scans needs a `group_operation`, and all of them need
  SPIR-V 1.3 and a device that supports them:

```yaml
emit:
  - { opcode: GroupNonUniformFMax, group_operation: reduce, operands: [{ capture: brightness }], replace_captured: brightest }
```

  These can be emitted too:

| opcode | operands |
|---|---|
| `CompositeConstruct` | 2 to 4 numbers or vectors, for a vector of all of their components |
| `ImageSampleImplicitLod` | a texture, a sampler, the coordinate. Pixel shaders only |
| `ImageSampleExplicitLod` | the same and the mip level |
| `ImageFetch` | a texture, the coordinate and the mip level, as integers |
| `RawBufferLoad` | a buffer and the offset in bytes. For a structured one the element comes first |
| the others of [this table](spirv_resources.md) | comparisons, gathers, sizes, UAVs, buffers, atomics and barriers |

  Reads of a texture have 4 components. A layer is the last component of the coordinate. Textures, samplers and buffers are added
  ones or [the shader's own](spirv_resources.md#which-resource).
- `image_operand` marks the operands of such an instruction that SPIR-V calls so. They come last, in any order: `Bias`, `Lod`,
  `Grad` (twice, for x and y), `ConstOffset`, `Offset`, `Sample`, `MinLod`.

```yaml
emit:
  - opcode: ImageSampleImplicitLod
    operands: [{ handle: lut }, { handle: linear_clamp }, { capture: uv }, { image_operand: Bias, constant: -1 }, { image_operand: ConstOffset, constant: [1, 0] }]
    replace_captured: old
```

- Some instructions have an effect, and no result. They can only be an entry of `emit`,
  without `name` and `replace_captured`, and a rule with one doesn't have to replace
  anything. They run at the matched instruction ([places](#places)) and always stay in the shader, with what they use:

| opcode | operands |
|---|---|
| `Nop` | none. It does nothing, but shows where a rule matches |
| `StoreOutput` | an output and the value, see [below](#writing-and-reading-outputs) |
| `Kill` | a bool: the pixel is [discarded](#discarding-a-pixel) where it is true |
| `ImageWrite`, `RawBufferStore`, `Store` | [where](spirv_resources.md) and the value |
| `ControlBarrier`, `MemoryBarrier` | [scopes and semantics](spirv_resources.md#barriers) |

  `LoadOutput`, `ImageRead` and [atomics](spirv_resources.md#atomics) run at the matched instruction too, but they have a result: they can
  have a `name`, replace a value and be an operand. So do reads of a buffer that the shader can write.

- `replace_captured` names a capture of this rule. Without `feeds`, everything that
  uses it gets the new value, except the instructions of the match itself. It has
  to be the whole result of one instruction.

What nothing uses anymore is removed after the rule. The other instructions
aren't changed.

#### Writing and reading outputs

```yaml
- kind: add_resource
  name: add
  outputs:
    - { handle: velocity, location: 1, vector_size: 2 }
    - { handle: color, location: 0 }
- kind: apply_rule
  name: at_the_end
  match_mode: match_all
  rewrite_mode: before
  rule:
    match: { opcode: Return, entry_point: true }
    emit:
      - { opcode: StoreOutput, operands: [{ handle: velocity }, { constant: [0, 0] }] }
      - { name: drawn, opcode: LoadOutput, operands: [{ handle: color, components: xyz }] }
      - { opcode: StoreOutput, operands: [{ handle: color, components: xyz }, { opcode: FMul, operands: [{ capture: drawn }, { constant: 0.5 }] }] }
```

- The output is the `handle` of an [added](#inputs-and-outputs-1) one, which can be one that the shader has
  already, or the `capture` of a pointer to one:

```yaml
match: { opcode: Store, operands: [{ output: { built_in: Position }, capture: position }, { capture: value }] }
emit: [{ opcode: StoreOutput, operands: [{ capture: position, components: w }, { constant: 1 }] }]
```

- `components` of the output are those that are written or read, in this order. The others stay as they are. Without
  it that is all of them, or what a captured pointer points to.
- The value needs as many components, or one for all, and the type of the output. A constant gets it.
- `LoadOutput` gives what is written so far, by the shader and by rules. A later store doesn't change it. Something has
  to be written on every way there, otherwise it is an error.
- **An added output has to be written on every way through the shader** that doesn't discard the pixel, with all of
  its components. That is checked when the whole recipe has run, so several rules can do it together. A
  rule that doesn't match, or whose `condition` is false, writes nothing. When the recipe changes something else then,
  it is an error: give the `add_resource` step the same condition. An output that the shader had before isn't checked.
- `feeds` and patterns of later steps find what a rule has written.
- **`FragDepth`.** A shader can promise the depth test that its depth is only greater, less or unchanged (`DepthGreater`,
  `DepthLess`, `DepthUnchanged`, D3D's `SV_DepthGreaterEqual` and `SV_DepthLessEqual`). The test may rely on it, so
  `StoreOutput` to `FragDepth` takes the promise out, and the early test that it allows is lost. A rule
  that changes the shader's own value with `replace_captured` leaves the promise in: use `StoreOutput` when the new
  depth can break it. With `EarlyFragmentTests` a written depth does nothing, so that is an error.

#### An input at another place in the pixel

```yaml
- kind: add_resource
  name: add
  inputs: [{ handle: uv, location: 1, vector_size: 2 }]
- kind: apply_rule
  name: at_the_sample
  rule:
    match: { opcode: FMul, capture: product, operands: [{ input: { location: 0 }, capture: color }] }
    emit:
      - { name: there, opcode: GLSL.InterpolateAtOffset, operands: [{ handle: uv }, { constant: [0.25, -0.25] }] }
      - { name: color_there, opcode: GLSL.InterpolateAtCentroid, operands: [{ capture: color }] }
      - { opcode: FMul, operands: [{ capture: color_there }, { capture: there, components: x }], replace_captured: product }
```

`GLSL.InterpolateAtCentroid`, `GLSL.InterpolateAtSample` and `GLSL.InterpolateAtOffset` are HLSL's `EvaluateAttributeCentroid`,
`EvaluateAttributeAtSample` and `EvaluateAttributeSnapped`, for pixel shaders.

- The input is the `handle` of an added one, or the `capture` of a value that is read from one, or of a pointer to one. It has a
  location and 32 bit floats: a built-in as `FragCoord` can't be used. `components` picks some of its components.
- The sample is an integer. The offset is two floats, in pixels from the center, y down. An integer of D3D's is
  1/16 of a pixel, so divide it by 16. Vulkan's devices only have to take offsets from -0.5 to 0.4375, D3D's
  range: `minInterpolationOffset` and `maxInterpolationOffset` are the limits.
- They add the capability `InterpolationFunction`, for which the device needs the feature `sampleRateShading`. The
  shader still runs once per pixel.

#### Discarding a pixel

```yaml
emit: [{ opcode: Kill, operands: [{ opcode: FOrdLessThan, operands: [{ capture: alpha }, { constant: 0.5 }] }] }]
```

It is SM5's `discard_nz`; for `discard_z` give it a `LogicalNot`. The instruction depends on what the game's device can do:

| module | instruction |
|---|---|
| has the capability `DemoteToHelperInvocation`, as those of DXVK, and of DXC for Vulkan 1.3, that discard pixels themselves | `DemoteToHelperInvocation`, as D3D: the pixel isn't drawn, and derivatives in its neighbors stay right |
| hasn't | `Kill`, so nothing new has to be enabled. Derivatives after it are undefined in the neighbors, so put it behind the texture reads |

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
      match: { opcode: saturate, capture: clamped, feeds: { output: 0, components: xyz } }
      emit:
        - { name: graded, opcode: ImageSampleExplicitLod, operands: [{ handle: lut }, { handle: linear_clamp }, { capture: clamped, components: xyz }, { constant: 0 }] }
        - { name: tinted, opcode: FMul, operands: [{ capture: graded, components: xyz }, { cbuffer_field: { handle: settings, field: tint } }] }
        - { opcode: CompositeConstruct, operands: [{ capture: tinted }, { capture: clamped, components: w }], replace_captured: clamped }
```

| list | fields |
|---|---|
| `textures` | what is only read: `kind`, `element_type` (`F32` by default, `U32`, `I32`), `stride` |
| `uavs` | the same, and `format`, `globally_coherent` |
| `cbuffers` | `fields` (required), `type`, `size`: as in [resource declarations](resource_declarations.md#cbuffer-fields) |
| `samplers` | |
| `inputs` | `built_in`, or `location` with `component`, `comp_type`, `vector_size`, `interp_mode` |
| `outputs` | the same without `interp_mode` |

- The step only declares. Emits of later rules read [textures and buffers](spirv_resources.md), cbuffers and
  inputs, and read and write UAVs and [outputs](#writing-and-reading-outputs).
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
  resource in the module is an error. Two variables of the same kind can share one when
  both are only read, but not one that DXP has chosen. For a resource that the shader or
  the recipe can write, capture the shader's own, or use the handle that it has already.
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
  (DXVK 3) can't have it: its reads and writes say it themselves, and DXP adds that to those of a rule.
- There is no counter of a UAV as in D3D. Add a buffer of your own for it,
  `{handle: counter, kind: RawBuffer, element_type: U32}` in `uavs`, and count with [`AtomicIAdd`](spirv_resources.md#counters).

Some features don't show in the module's capabilities, so the host has to know about them ([all of them](spirv_resources.md#what-the-host-has-to-enable)):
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
| all but ray tracing | `SubgroupLocalInvocationId`, `SubgroupSize`: the index in the [wave](spirv_arithmetic.md#waves-and-quads) and its size. They need SPIR-V 1.3 | |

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
    - { name: rest, opcode: FSub, operands: [{ constant: 1 }, { capture: factor }] }
    - { name: first, opcode: FMul, operands: [{ capture: a }, { capture: rest }] }
  return: { opcode: mad, operands: [{ capture: b }, { capture: factor }, { capture: first }] }
```

`emit: [{function: blend, operands: [{capture: x}, {capture: y}, {constant: 0.5, component_type: F32}], ...}]`
calls it. The parameters are the only captures the function has, and they have no
type: its instructions are made where it is called, so the same function works on
numbers and vectors. It can call functions that are declared before it.

A function can have instructions with an effect in its `emit`, without a `name`. Then
`return` is optional, and a function without it is called like such an instruction.

## Not carried over

What SM5 or SM6 recipes have and SPIR-V recipes don't, and what to use instead:

| SM5, SM6 | instead |
|---|---|
| `rewrite_mode: replace_range` and its offsets, a `match` that lists several instructions, and the blobs of SM5 (`match_blob`, `emit_blob`, `scope`) | One pattern with the calculation behind it. Compilers put other instructions in between, so neighbors mean nothing. Replace the last value: what nothing uses anymore is removed |
| `temps` (SM5) | The `name` of an `emit` |
| `declare_template`, `template` (SM5) | [`declare_function`](#declare_function) |
| `repeat` (SM5) | Write the entries out. YAML's anchors and aliases keep them short. SM6 has none either |
| `export_as` | `capture`, see [exports](#exports) |
| `upgrade_to_sm51`, `update_metadata` (SM5) | Nothing: a `set` always works, and DXP keeps the shader's interface up to date |
| `has_counter` (SM5) | A buffer of your own and [`AtomicIAdd`](spirv_resources.md#counters) |
| One recipe for all | One file for each of SM5, SM6 and SPIR-V. Bindings, names and instructions differ |

Instructions without a counterpart, with the reasons: [calculations](spirv_arithmetic.md#without-a-recipe), and the
rows with a `-` in the third column of [resource instructions](spirv_resources.md#textures).

`spirv_parity_test` has the rest: the same change as an SM5, an SM6 and a SPIR-V recipe for each ability, and the
numbers that all of them have to give.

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
