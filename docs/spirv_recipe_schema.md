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
| `check_shader_version` | Matches when the module has the SPIR-V version `major`.`minor` |
| `check_opcode_count` | Counts the instructions named in `opcodes` |
| `check_resource_count` | Counts descriptors: `textures` (combined ones too), `samplers`, `cbuffers`, `uavs`, `total`. An array counts once |

There are no steps yet that add resources or functions, and rules can't read
textures or buffers that the shader doesn't read already.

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
| `rule.emit` | optional list of values to make; at least one needs `replace_captured` |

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
| `capture` | names the value, for `emit` and for later steps |
| `match_capture` | the value has to be the one captured before, by an earlier operand or step |

A value is followed to where it is calculated, component by component: through
copies, vectors that are taken apart and put together, and local variables with
one possible value. Such instructions can't be matched themselves. All components
of a matched instruction have to match.

Function calls aren't followed yet, so a value that a function returns or gets
as a parameter matches only a pattern without `op`.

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

Each entry, and each operand, is one of `op`, `capture` or `constant`.

- `capture` is a captured value or the `name` of an earlier entry.
- Operands need the same type; constants get it from the others. `type` is only for
  conversions (`ConvertFToU`, `Bitcast`, ...), which need it, and for constants
  that aren't an operand.
- Numbers and vectors can be mixed: a number is used for every component.
- Only instructions that calculate a number from numbers can be emitted, not
  samples, loads or stores.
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

## C++

```cpp
#include <dxp/spirv/Recipe.hpp>

const auto recipe = dxp::spirv::Recipe::ParseFromFile("unclamp.recipe.yml");
const auto report = recipe->Execute(module_bytes);  // std::span<const uint8_t>
if (report && report->modified) UseModule(report->output_bytes);
```
