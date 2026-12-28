# Arithmetic of SM5 and DXIL in SPIR-V recipes

Every instruction of SM5 and DXIL that calculates a value from values, and what a
[SPIR-V recipe](spirv_recipe_schema.md) emits for the same result. The names in the third column
are the `op` of an `emit` and of a pattern: each can be matched too, except `CompositeConstruct`,
which patterns are followed through. `F(a, b)` stands for
`{op: F, operands: [{capture: a}, {capture: b}]}`, a number for a `constant`.

`spirv_arithmetic_test` has a case for each of them, and fails when this table and what DXP can emit
aren't the same.

## Differences that apply to many

- **Types.** Registers of SM5 and integers of DXIL have no sign, SPIR-V's have. `Bitcast` with
  `type: U32` or `I32` changes the type and nothing else. `UDiv`, `UMod`, `UDot` and the instructions with
  a carry need unsigned operands.
- **Bools.** A comparison gives a bool, not SM5's mask of 0 or ~0. `Select(c, -1, 0)` makes the
  mask, `INotEqual(mask, 0)` the bool. `and` of a mask and a number is `Select(c, number, 0)`.
- **Undefined results.** Where D3D defines the result for every number, SPIR-V often doesn't. The last
  column says where. Constant operands in range need nothing. A driver can do anything with the
  others, so guard an operand before the instruction, not the result after it.
- **Source and result modifiers** are instructions: `FNegate`, `GLSL.FAbs`, `saturate`.
- **Two results.** `IAddCarry`, `ISubBorrow`, `UMulExtended`, `SMulExtended`, `GLSL.ModfStruct` and
  `GLSL.FrexpStruct` make a structure. Emitted, it is a value of two components: `x` is the first
  result, `y` the second. So their operands have one component; write one for each component of a
  vector. A pattern matches the instruction for both of its results and can't tell them apart.
- **Sizes.** Other types than 32 bit ones and bool have to be in the module already, as they need a
  capability. Bit fields, bit counts, `GLSL.Find*`, derivatives and `GLSL.Pack*` work with 32 bits
  only, functions like `GLSL.Sin` and `GLSL.Pow` not with 64.

## Floats

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `mov`, `dmov` | - | - | Not needed: `{capture: a}` is the value |
| `add`, `dadd` | `fadd` | `FAdd(a, b)` | |
| - | `fsub` | `FSub(a, b)` | |
| `mul`, `dmul` | `fmul` | `FMul(a, b)` | |
| `div`, `ddiv` | `fdiv` | `FDiv(a, b)` | |
| `rcp`, `drcp` | - | `FDiv(1, a)` | |
| - | `frem` | `FRem(a, b)` | Undefined for b = 0. HLSL's `fmod` |
| `mad` | `FMad` | `mad(a, b, c)` | |
| `dfma` | `Fma` | `GLSL.Fma(a, b, c)` | It may be rounded twice |
| `dp2`, `dp3`, `dp4` | `Dot2`, `Dot3`, `Dot4`, `FDot` | `Dot(a, b)` | The vectors have the width: use `components` |
| `min`, `dmin` | `FMin` | `GLSL.NMin(a, b)` | `GLSL.FMin` may return NaN when one operand is NaN |
| `max`, `dmax` | `FMax` | `GLSL.NMax(a, b)` | The same for `GLSL.FMax` |
| `_sat` | `Saturate` | `saturate(a)` | NaN becomes 0. That isn't certain with `GLSL.FClamp` |
| `_abs` | `FAbs` | `GLSL.FAbs(a)` | |
| `-` | `fsub -0, a` | `FNegate(a)` | |
| `frc` | `Frc` | `GLSL.Fract(a)` | |
| `round_ne` | `Round_ne` | `GLSL.RoundEven(a)` | With `GLSL.Round` the driver chooses how 0.5 is rounded |
| `round_ni` | `Round_ni` | `GLSL.Floor(a)` | |
| `round_pi` | `Round_pi` | `GLSL.Ceil(a)` | |
| `round_z` | `Round_z` | `GLSL.Trunc(a)` | |
| `exp` | `Exp` | `GLSL.Exp2(a)` | `GLSL.Exp` is the one of base e |
| `log` | `Log` | `GLSL.Log2(a)` | Not defined below 0, D3D gives NaN. `GLSL.Log` is the one of base e |
| `sqrt` | `Sqrt` | `GLSL.Sqrt(a)` | Not defined below 0, D3D gives NaN |
| `rsq` | `Rsqrt` | `GLSL.InverseSqrt(a)` | Not defined for 0 and below, D3D gives infinity for 0 and NaN below |
| `sincos` | `Sin`, `Cos` | `GLSL.Sin(a)`, `GLSL.Cos(a)` | |
| - | `Tan`, `Asin`, `Acos`, `Atan` | `GLSL.Tan(a)`, `GLSL.Asin(a)`, `GLSL.Acos(a)`, `GLSL.Atan(a)` | |
| - | `Hsin`, `Hcos`, `Htan` | `GLSL.Sinh(a)`, `GLSL.Cosh(a)`, `GLSL.Tanh(a)` | |
| - | `IsNaN` | `IsNan(a)` | |
| - | `IsInf` | `IsInf(a)` | |
| - | `IsFinite` | `LogicalNot(LogicalOr(IsNan(a), IsInf(a)))` | |
| - | `IsNormal` | `ULessThan(ISub(BitwiseAnd(Bitcast(a), 2147483647), 8388608), 2130706432)` | `Bitcast` to `U32` |
| `deriv_rtx_coarse`, `deriv_rty_coarse` | `DerivCoarseX`, `DerivCoarseY` | `DPdxCoarse(a)`, `DPdyCoarse(a)` | Pixel shaders only, as all of these. Adds the capability `DerivativeControl` |
| `deriv_rtx_fine`, `deriv_rty_fine` | `DerivFineX`, `DerivFineY` | `DPdxFine(a)`, `DPdyFine(a)` | The same |
| `deriv_rtx`, `deriv_rty` | - | `DPdx(a)`, `DPdy(a)` | The driver chooses coarse or fine. HLSL's `ddx` is coarse in SM5 and DXIL |
| - | `Dot2AddHalf` | `FAdd(FConvert(Dot(a, b)), c)` | The module needs the 16 bit float |

## Integers

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `iadd` | `add` | `IAdd(a, b)` | |
| - | `sub` | `ISub(a, b)` | |
| `ineg` | `sub 0, a` | `SNegate(a)` | |
| `imul`, `umul` (low) | `mul` | `IMul(a, b)` | |
| `umul` (high) | `UMul` | `UMulExtended(a, b)` | `x` is the low half, `y` the high one. SM5 names the high one first |
| `imul` (high) | `IMul` | `SMulExtended(a, b)` | The same |
| `imad`, `umad` | `IMad`, `UMad` | `IAdd(IMul(a, b), c)` | `mad` is for floats |
| `uaddc` | `UAddc` | `IAddCarry(a, b)` | `x` is the sum, `y` the carry |
| `usubb` | `USubb` | `ISubBorrow(a, b)` | `x` is the difference, `y` the borrow |
| `udiv` | `UDiv` | `udiv(a, b)`, `umod(a, b)` | ~0 for b = 0, where `UDiv` and `UMod` are undefined |
| - | `udiv`, `urem` | `UDiv(a, b)`, `UMod(a, b)` | Undefined for b = 0 in DXIL too |
| - | `sdiv`, `srem` | `SDiv(a, b)`, `SRem(a, b)` | Undefined for b = 0, and for the lowest number by -1 |
| `imin`, `imax` | `IMin`, `IMax` | `GLSL.SMin(a, b)`, `GLSL.SMax(a, b)` | |
| `umin`, `umax` | `UMin`, `UMax` | `GLSL.UMin(a, b)`, `GLSL.UMax(a, b)` | |
| `ishl` | `shl` | `ShiftLeftLogical(a, BitwiseAnd(n, 31))` | Undefined for n above 31, D3D takes the low 5 bits. A constant up to 31 needs no `BitwiseAnd` |
| `ushr` | `lshr` | `ShiftRightLogical(a, BitwiseAnd(n, 31))` | The same |
| `ishr` | `ashr` | `ShiftRightArithmetic(a, BitwiseAnd(n, 31))` | The same |
| `and`, `or`, `xor`, `not` | `and`, `or`, `xor` | `BitwiseAnd(a, b)`, `BitwiseOr(a, b)`, `BitwiseXor(a, b)`, `Not(a)` | For bools see below |
| `ubfe` | `Ubfe` | `BitFieldUExtract(a, offset, width)` | SPIR-V has the value first, D3D last, after width and offset. One offset and width for all components. Undefined when they go over bit 31, see below |
| `ibfe` | `Ibfe` | `BitFieldSExtract(a, offset, width)` | The same |
| `bfi` | `Bfi` | `BitFieldInsert(base, a, offset, width)` | The same: D3D's order is width, offset, a, base |
| `bfrev` | `Bfrev` | `BitReverse(a)` | |
| `countbits` | `Countbits` | `BitCount(a)` | |
| `firstbit_lo` | `FirstbitLo` | `GLSL.FindILsb(a)` | ~0 for no bit, as D3D |
| `firstbit_hi` | `FirstbitHi` | `GLSL.FindUMsb(a)` | Counts from bit 0, D3D from bit 31. HLSL's `firstbithigh` is this one. See below |
| `firstbit_shi` | `FirstbitSHi` | `GLSL.FindSMsb(a)` | The same |
| - | `Dot4AddU8Packed` | `IAdd(UDot(a, b), c)` | Adds the capabilities `DotProduct` and `DotProductInput4x8BitPacked`, and before SPIR-V 1.6 the extension `SPV_KHR_integer_dot_product` |
| - | `Dot4AddI8Packed` | `IAdd(SDot(a, b), c)` | The same |
| `msad` | `Msad` | - | No instruction has it. Take the bytes with `BitFieldUExtract`, and add up `Select(ref, abs(ref - src), 0)` in a `declare_function` |

D3D's meaning for numbers that SPIR-V leaves undefined, where a recipe can't know that they are in range:

- `ubfe`, `ibfe`, `bfi`: the offset is `o = BitwiseAnd(offset, 31)` and the width
  `GLSL.UMin(BitwiseAnd(width, 31), ISub(32, o))`. A width of 0 gives 0, or the base, in both.
- `firstbit_hi`: with `n = GLSL.FindUMsb(a)` it is `Select(IEqual(n, -1), n, ISub(31, n))`.

## Comparisons, bools and selection

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `eq`, `deq` | `fcmp oeq` | `FOrdEqual(a, b)` | False for NaN |
| `ne`, `dne` | `fcmp une` | `FUnordNotEqual(a, b)` | True for NaN. `FOrdNotEqual` isn't |
| `lt`, `dlt` | `fcmp olt` | `FOrdLessThan(a, b)` | |
| `ge`, `dge` | `fcmp oge` | `FOrdGreaterThanEqual(a, b)` | |
| - | `fcmp ogt`, `ole`, `one` | `FOrdGreaterThan(a, b)`, `FOrdLessThanEqual(a, b)`, `FOrdNotEqual(a, b)` | |
| - | `fcmp ueq`, `ult`, `ugt`, `ule`, `uge` | `FUnordEqual(a, b)`, `FUnordLessThan(a, b)`, `FUnordGreaterThan(a, b)`, `FUnordLessThanEqual(a, b)`, `FUnordGreaterThanEqual(a, b)` | |
| - | `fcmp uno`, `ord` | `LogicalOr(IsNan(a), IsNan(b))` | `ord`: with `LogicalNot` |
| `ieq`, `ine` | `icmp eq`, `ne` | `IEqual(a, b)`, `INotEqual(a, b)` | |
| `ilt`, `ige` | `icmp slt`, `sge` | `SLessThan(a, b)`, `SGreaterThanEqual(a, b)` | |
| `ult`, `uge` | `icmp ult`, `uge` | `ULessThan(a, b)`, `UGreaterThanEqual(a, b)` | |
| - | `icmp sgt`, `sle`, `ugt`, `ule` | `SGreaterThan(a, b)`, `SLessThanEqual(a, b)`, `UGreaterThan(a, b)`, `ULessThanEqual(a, b)` | |
| `movc`, `dmovc` | `select` | `Select(c, a, b)` | The condition is a bool |
| `swapc` | - | `Select(c, b, a)`, `Select(c, a, b)` | |
| `and`, `or`, `xor`, `not` of masks | `and`, `or`, `xor` of `i1` | `LogicalAnd(a, b)`, `LogicalOr(a, b)`, `LogicalNotEqual(a, b)`, `LogicalNot(a)`, `LogicalEqual(a, b)` | |
| `or` of all components | `or` of all, `VectorReduceOr` | `Any(a)` | Of bools. HLSL's `any` |
| `and` of all components | `and` of all, `VectorReduceAnd` | `All(a)` | Of bools. HLSL's `all` |

## Conversions

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `ftoi` | - | `ftoi(a)` | Clamps to the range, NaN becomes 0. `ConvertFToS` is undefined there |
| `ftou` | - | `ftou(a)` | The same, `ConvertFToU` is undefined there |
| `dtoi`, `dtou` | `fptosi`, `fptoui`, `LegacyDoubleToSInt32`, `LegacyDoubleToUInt32` | `ConvertFToS(a)`, `ConvertFToU(a)` | Undefined out of range. For `dtoi` and `dtou` clamp with `GLSL.NClamp` first: the limits are doubles |
| `itof`, `itod` | `sitofp` | `ConvertSToF(a)` | |
| `utof`, `utod` | `uitofp` | `ConvertUToF(a)` | Of a bool: `Select(c, 1, 0)` |
| `dtof`, `ftod` | `fptrunc`, `fpext`, `LegacyDoubleToFloat` | `FConvert(a)` | |
| - | `trunc`, `zext` | `UConvert(a)` | To an unsigned type. Of a bool: `Select(c, 1, 0)` |
| - | `sext` | `SConvert(a)` | Of a bool: `Select(c, -1, 0)` |
| - | `bitcast`, `BitcastF32toI32` and the like | `Bitcast(a)` | Types of the same size |
| `f32tof16` | `LegacyF32ToF16` | `GLSL.PackHalf2x16(CompositeConstruct(a, 0))` | One component at a time. D3D rounds to 0, here the driver chooses the rounding |
| `f16tof32` | `LegacyF16ToF32` | `GLSL.UnpackHalf2x16(a)` | One component at a time: `components: x` is of the low 16 bits, `y` of the high ones. Denormals can become 0 |
| - | - | `QuantizeToF16(a)` | Both of these at once. Denormals become 0 |
| - | `MakeDouble` | `GLSL.PackDouble2x32(CompositeConstruct(low, high))` | |
| - | `SplitDouble` | `GLSL.UnpackDouble2x32(a)` | `x` is the low half |
| - | `Unpack4x8` | `BitFieldUExtract(a, 8, 8)`, `BitFieldSExtract(a, 8, 8)` | One for each byte |
| - | `Pack4x8` | `BitFieldInsert(a, b, 8, 8)` | One for each byte after the first. To clamp, `GLSL.SClamp` or `GLSL.UClamp` first |

## Vectors

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| swizzles, masks | `shufflevector` | `CompositeConstruct(a, b)` | And `components` of any value |
| `x#[i]` | `extractelement` | `VectorExtractDynamic(v, i)` | Up to 4 components. Undefined for an index past the end |
| `x#[i]` | `insertelement` | `VectorInsertDynamic(v, a, i)` | The same |

## Functions of HLSL that D3D's compilers write out

They are one instruction in SPIR-V, so shaders have them and recipes can make them.

| HLSL | | SPIR-V recipe | Differences |
|---|---|---|---|
| `pow` | | `GLSL.Pow(a, b)` | D3D's is `exp2(b * log2(a))`. Undefined for a < 0, and for a = 0 with b <= 0 |
| `exp`, `log` | | `GLSL.Exp(a)`, `GLSL.Log(a)` | |
| `lerp` | | `GLSL.FMix(a, b, t)` | |
| `clamp` | | `GLSL.NClamp(a, low, high)`, `GLSL.FClamp(a, low, high)`, `GLSL.SClamp(a, low, high)`, `GLSL.UClamp(a, low, high)` | Undefined for low > high |
| `step`, `smoothstep` | | `GLSL.Step(edge, a)`, `GLSL.SmoothStep(low, high, a)` | |
| `sign`, `abs` | | `GLSL.FSign(a)`, `GLSL.SSign(a)`, `GLSL.SAbs(a)` | HLSL's `sign` gives an integer |
| `min`, `max`, `round` | | `GLSL.FMin(a, b)`, `GLSL.FMax(a, b)`, `GLSL.Round(a)` | Without D3D's meaning, see above |
| `atan2` | | `GLSL.Atan2(y, x)` | Undefined when both are 0 |
| `radians`, `degrees` | | `GLSL.Radians(a)`, `GLSL.Degrees(a)` | |
| `length`, `distance`, `normalize` | | `GLSL.Length(a)`, `GLSL.Distance(a, b)`, `GLSL.Normalize(a)` | |
| `cross` | | `GLSL.Cross(a, b)` | 3 components |
| `reflect`, `refract`, `faceforward` | | `GLSL.Reflect(i, n)`, `GLSL.Refract(i, n, eta)`, `GLSL.FaceForward(n, i, ng)` | `eta` has one component |
| `ldexp` | | `GLSL.Ldexp(a, exponent)` | The exponent is an integer |
| `frexp` | | `GLSL.FrexpStruct(a)` | `x` is the significand, `y` the exponent as a float |
| `modf` | | `GLSL.ModfStruct(a)` | `x` is the fraction, `y` the whole number |
| `fwidth` | | `Fwidth(a)`, `FwidthFine(a)`, `FwidthCoarse(a)` | |
| - | | `FMod(a, b)`, `SMod(a, b)` | The sign is that of b. Undefined for b = 0 |
| - | | `GLSL.Asinh(a)`, `GLSL.Acosh(a)`, `GLSL.Atanh(a)` | |
| - | | `GLSL.PackSnorm4x8(a)`, `GLSL.PackUnorm4x8(a)`, `GLSL.PackSnorm2x16(a)`, `GLSL.PackUnorm2x16(a)` | They clamp |
| - | | `GLSL.UnpackSnorm4x8(a)`, `GLSL.UnpackUnorm4x8(a)`, `GLSL.UnpackSnorm2x16(a)`, `GLSL.UnpackUnorm2x16(a)` | |

## Without a recipe

| SM5 | DXIL | SPIR-V recipe | Why |
|---|---|---|---|
| - | `Wave*`, `Quad*` | - | They calculate from other pixels or threads. SPIR-V has them from version 1.3 on (`GroupNonUniform*`), with features that the device may not have. They can be matched |
| `eval_*` | `EvalCentroid`, `EvalSnapped`, `EvalSampleIndex` | - | Reads of an input, not of a value |
| - | matrices, linear algebra | - | Values of a recipe are numbers and vectors. Take the columns of a matrix one by one |
| - | `alloca`, `load`, `store`, `getelementptr`, `phi`, `extractvalue` | - | A named emit is the variable, and patterns are followed through these |
