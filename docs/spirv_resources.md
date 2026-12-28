# Resource instructions of SM5 and DXIL in SPIR-V recipes

Every instruction of SM5 and DXIL that reads, writes or asks a texture, a buffer or shared memory, and what a
[SPIR-V recipe](spirv_recipe_schema.md) emits for the same. `F(a, b)` stands for
`{opcode: F, operands: [a, b]}`, and an operand after the plain ones like `Bias: n` for
`{image_operand: Bias, capture: n}`. `tex`, `samp` and `buf` are a `handle` or a `capture`, see
[which resource](#which-resource).

The names in the third column are the `opcode` of an `emit`. `spirv_images_test` and `spirv_buffers_test` have cases for
them, and fail when this table and what DXP can emit aren't the same. Calculations are in
[another table](spirv_arithmetic.md).

## Textures

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `sample` | `Sample` | `ImageSampleImplicitLod(tex, samp, uv)` | Pixel shaders only, see [implicit levels](#implicit-levels) |
| `sample_b` | `SampleBias` | `ImageSampleImplicitLod(tex, samp, uv, Bias: n)` | The same |
| `sample_l` | `SampleLevel` | `ImageSampleExplicitLod(tex, samp, uv, level)` | |
| `sample_d` | `SampleGrad` | `ImageSampleExplicitLod(tex, samp, uv, Grad: ddx, Grad: ddy)` | |
| `sample_c` | `SampleCmp` | `ImageSampleDrefImplicitLod(tex, samp, uv, ref)` | Needs a comparison sampler. One number, not four. Not for a `Texture3D` |
| - | `SampleCmpBias` | `ImageSampleDrefImplicitLod(tex, samp, uv, ref, Bias: n)` | The same |
| `sample_c_lz` | `SampleCmpLevelZero`, `SampleCmpLevel` | `ImageSampleDrefExplicitLod(tex, samp, uv, ref, level)` | The same |
| - | `SampleCmpGrad` | `ImageSampleDrefExplicitLod(tex, samp, uv, ref, Grad: ddx, Grad: ddy)` | The same |
| `gather4` | `TextureGather` | `ImageGather(tex, samp, uv, component)` | The component is a constant. 2D textures and cubes only, as in D3D |
| `gather4_c` | `TextureGatherCmp` | `ImageDrefGather(tex, samp, uv, ref)` | |
| `gather4_po` | `TextureGather` | `ImageGather(tex, samp, uv, component, Offset: o)` | An offset that isn't constant needs `ImageGatherExtended`. For four offsets write four gathers, as DXC does |
| `gather4_po_c` | `TextureGatherCmp` | `ImageDrefGather(tex, samp, uv, ref, Offset: o)` | The same |
| - | `TextureGatherRaw` | `ImageGather(tex, samp, uv, component)` | Of a texture with integers |
| `ld` | `TextureLoad` | `ImageFetch(tex, at, level)` | Integer coordinates. Without a level it is 0 |
| `ld2dms` | `TextureLoad` | `ImageFetch(tex, at, Sample: n)` | The index of the sample is required |
| `ld` (buffer) | `BufferLoad` | `ImageFetch(tex, at)` | Of a `TypedBuffer` |
| `ld_uav_typed` | `TextureLoad`, `BufferLoad` | `ImageRead(tex, at)` | Always four numbers. `Sample: n` for a texture with samples |
| `store_uav_typed` | `TextureStore`, `BufferStore` | `ImageWrite(tex, at, value)` | As many numbers as the format has, or one for all of them. More are fine |
| - | `TextureStoreSample` | `ImageWrite(tex, at, value, Sample: n)` | |
| offsets (`_aoffimmi`) | operands of the above | `ConstOffset: o` | Constant, but in a gather it can be an `Offset`. Not for cubes |
| `_cl` (minimum level) | operand of the above | `MinLod: n` | With an implicit level, a bias or gradients. Adds the capability `MinLod` |
| `_s` (tiled resources), `check_access_fully_mapped` | `CheckAccessFullyMapped` | - | Needs the sparse reads of SPIR-V and the feature `shaderResourceResidency`. The usual instruction reads the same numbers |
| - | `WriteSamplerFeedback`, `WriteSamplerFeedbackBias`, `WriteSamplerFeedbackLevel`, `WriteSamplerFeedbackGrad` | - | Vulkan has no sampler feedback |

A coordinate has the layer of an array as its last component. A cube in an array has 4.

## Questions

They give integers without a sign, SM5 mostly floats: use `ConvertUToF`. `ImageQueryLod` gives floats.

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `resinfo` | `GetDimensions` | `ImageQuerySizeLod(tex, level)` | The last component is the number of layers, of whole cubes in an array of cubes |
| `resinfo` (number of levels) | `GetDimensions` | `ImageQueryLevels(tex)` | |
| `resinfo` (UAV, samples), `bufinfo` (typed) | `GetDimensions` | `ImageQuerySize(tex)` | For what has no levels |
| `sampleinfo` (texture) | `GetDimensions` | `ImageQuerySamples(tex)` | |
| `sampleinfo` (rasterizer) | `RenderTargetGetSampleCount` | - | A pixel shader doesn't know it. The host does: put it into a cbuffer |
| `samplepos` | `Texture2DMSGetSamplePosition`, `RenderTargetGetSamplePosition` | - | There is no instruction. Use the standard locations of the specification as constants, or a cbuffer |
| `lod` | `CalculateLOD` | `ImageQueryLod(tex, samp, uv)` | Pixel shaders only. `x` is clamped to the levels that exist, `y` isn't. The coordinate has no layer |
| `bufinfo` (structured) | `GetDimensions` | `ArrayLength(buf)` | The number of elements |
| `bufinfo` (raw) | `GetDimensions` | `IMul(ArrayLength(buf), 4)` | `ArrayLength` counts numbers of 4 bytes, D3D bytes |

## Buffers and shared memory

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `ld_raw` | `RawBufferLoad`, `BufferLoad` | `RawBufferLoad(buf, offset)` | The offset is in bytes. `components: xyzw` of `buf` reads 4 numbers, without it one |
| `ld_structured` | `RawBufferLoad`, `BufferLoad`, `RawBufferVectorLoad` | `RawBufferLoad(buf, element, offset)` | The same, with the offset in the element |
| `store_raw` | `RawBufferStore`, `BufferStore` | `RawBufferStore(buf, offset, value)` | As many numbers as the value has, or where `components` says |
| `store_structured` | `RawBufferStore`, `BufferStore`, `RawBufferVectorStore` | `RawBufferStore(buf, element, offset, value)` | The same |
| `mov cb[n]` | `CBufferLoad`, `CBufferLoadLegacy` | `RawBufferLoad(buf, offset)` | For a cbuffer of the shader, with a constant offset: 16 times the register. An added one has [`cbuffer_field`](spirv_recipe_schema.md#emit) |
| `ld_raw`, `ld_structured` (`g#`) | `load` | `Load(place)` | What a captured pointer points to: a buffer's number or vector, or `groupshared` memory |
| `store_raw`, `store_structured` (`g#`) | `store` | `Store(place, value)` | The same |

- An offset is a multiple of the number's size. It can be any number when the buffer, or the element, is nothing
  but numbers of 4 bytes, as all added ones are. In others, which have members, it has to be constant.
- **Out of bounds** isn't what D3D defines, where a read gives 0 and a write is ignored. In Vulkan that depends on
  `robustBufferAccess2` and `robustImageAccess2`, which DXVK and vkd3d-proton enable.
- **`groupshared`** memory of the shader can be reached through a captured pointer, only at this place: other elements
  have no recipe. New memory can't be added, a UAV can do the same.
- An added buffer has numbers of its `element_type`, one of the shader has those that the module declares. `Bitcast` changes them.

## Atomics

`place` is a texture and a coordinate (`tex, at`, with samples also `Sample: n` at the end), a raw buffer and an
offset, a structured buffer, an element and an offset, or a captured pointer alone. All of them give the old value, which
the `imm_` instructions of SM5 do and the others don't. `atomic_iadd` and `imm_atomic_iadd` are the same recipe,
and so are the others.

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `atomic_iadd` | `AtomicBinOp` 0 | `AtomicIAdd(place, value)` | For a difference add the negative number |
| `atomic_and`, `atomic_or`, `atomic_xor` | `AtomicBinOp` 1, 2, 3 | `AtomicAnd(place, value)`, `AtomicOr(place, value)`, `AtomicXor(place, value)` | |
| `atomic_imin`, `atomic_imax` | `AtomicBinOp` 4, 5 | `AtomicSMin(place, value)`, `AtomicSMax(place, value)` | |
| `atomic_umin`, `atomic_umax` | `AtomicBinOp` 6, 7 | `AtomicUMin(place, value)`, `AtomicUMax(place, value)` | |
| `imm_atomic_exch` | `AtomicBinOp` 8 | `AtomicExchange(place, value)` | Works with floats too |
| `atomic_cmp_store`, `imm_atomic_cmp_exch` | `AtomicCompareExchange` | `AtomicCompareExchange(place, value, compared)` | SPIR-V's order: D3D has the compared number first. Floats only in added buffers, by their bits |
| `imm_atomic_alloc`, `imm_atomic_consume` | `BufferUpdateCounter` | `AtomicIAdd(buf, 0, 1)` | Added buffers have no counter, see [below](#counters). That of the game's own is a buffer in the module |

A texture needs the format `R32i` or `R32ui`, for `AtomicExchange` also `R32f`: Vulkan has no atomics on others.

In a **pattern** an atomic has the operands of SPIR-V: the pointer, the scope, the semantics (two of them for
`AtomicCompareExchange`), then the value. The pointer to a texel is an `ImageTexelPointer`:

```yaml
match:
  opcode: AtomicIAdd
  operands: [{ opcode: ImageTexelPointer, capture: texel, operands: [{ resource: { binding: 16 } }] }]
emit: [{ opcode: AtomicUMax, operands: [{ capture: texel }, { constant: 7 }] }]
```

### Counters

```yaml
- kind: add_resource
  name: add
  uavs: [{ handle: counter, set: 7, kind: RawBuffer, element_type: U32 }]
- kind: apply_rule
  name: count
  rewrite_mode: after
  rule:
    match: { opcode: Store, operands: [{ output: { location: 0 } }] }
    emit: [{ name: index, opcode: AtomicIAdd, operands: [{ handle: counter }, { constant: 0 }, { constant: 1 }] }]
```

`index` is what `IncrementCounter` returns. For `DecrementCounter` add 4294967295 and subtract 1 from the
result, as D3D returns the new number there. The host sets the counter to its first value.

## Barriers

The operands are constants with the numbers of SPIR-V, as DXC writes them: who waits (2 is the group), who sees the memory
(1 the device, 2 the group), and the semantics: 8 (acquire and release) and the memory, 64 for buffers, 256 for
`groupshared`, 2048 for textures.

| SM5 | DXIL | SPIR-V recipe | Differences |
|---|---|---|---|
| `sync_g` | `Barrier` 8 | `MemoryBarrier(2, 264)` | `GroupMemoryBarrier` |
| `sync_g_t` | `Barrier` 9 | `ControlBarrier(2, 2, 264)` | `GroupMemoryBarrierWithGroupSync` |
| `sync_ugroup` | `Barrier` 4 | `MemoryBarrier(2, 2120)` | |
| `sync_ugroup_t` | `Barrier` 5 | `ControlBarrier(2, 2, 2120)` | |
| `sync_ugroup_g`, `sync_ugroup_g_t` | `Barrier` 12, 13 | `MemoryBarrier(2, 2376)`, `ControlBarrier(2, 2, 2376)` | |
| `sync_uglobal` | `Barrier` 2 | `MemoryBarrier(1, 2120)` | `DeviceMemoryBarrier`. The only one for other stages than compute |
| `sync_uglobal_t` | `Barrier` 3 | `ControlBarrier(2, 1, 2120)` | `DeviceMemoryBarrierWithGroupSync` |
| `sync_uglobal_g`, `sync_uglobal_g_t` | `Barrier` 10, 11 | `MemoryBarrier(1, 2376)`, `ControlBarrier(2, 1, 2376)` | `AllMemoryBarrier`, `AllMemoryBarrierWithGroupSync` |
| `sync_t` | `Barrier` 1 | `ControlBarrier(2, 2, 0)` | |
| - | `BarrierByMemoryType`, `BarrierByMemoryHandle` | `MemoryBarrier(scope, semantics)` | One of the above. There is none for a single resource |
| - | `BarrierByNodeRecordHandle` | - | Vulkan has no such records |

DXP changes the numbers for a module with the Vulkan memory model (DXVK 3), so the recipe is the same.

## Which resource

A texture, a sampler or a buffer is

- the `handle` of an [added](spirv_recipe_schema.md#add_resource) one,
- or the `capture` of one of the shader: a pattern with `resource`, on an operand of an instruction that uses it. For a
  buffer that is a pointer into it, or a value that is loaded from it. `RawBufferLoad` starts at the beginning of the buffer
  again. `Load`, `Store` and atomics stay at the place: at all numbers of a loaded value that is captured whole, or
  at the ones that the capture has. For `y`, captured from `v.y`, `Store(y, 9)` writes that one, and the first component of `y` is `x`.

**The sampler of a texture.** GLSL and DXVK 2 have both in one, and other modules put them together before each read.
Such a capture is both: write it twice.

```yaml
match: { opcode: ImageSampleImplicitLod, capture: old, operands: [{ capture: tex }, { capture: uv }] }
emit: [{ opcode: ImageSampleExplicitLod, operands: [{ capture: tex }, { capture: tex }, { capture: uv, components: xy }, { constant: 0 }], replace_captured: old }]
```

An added sampler works with a texture of the shader. The sampler of a combined one only works with its own texture.

`components: xy` is there because a shader can give more than the texture needs, as those of Direct3D 9 do.

**Arrays.** A capture is the element that the shader takes. When that is another one for each pixel (`NonUniform`), what a rule
makes with it is marked the same way, and the module has the capability already. There is no recipe for another element, and
added resources are no arrays.

**Read-only and write-only.** A rule can't write what the module declares as `NonWritable`, or read what is
`NonReadable`.

**Functions.** A resource can't be passed to a `declare_function`. A `handle` in the function works.

## Where they run

What a write can change is read at the matched instruction: `ImageRead`, `Load` and `RawBufferLoad` of a UAV, atomics, writes and
barriers stay in their order there. Reads of what the shader can't write go where their value is needed, like a calculation.

**Coherence.** An added UAV with `globally_coherent`, and one of the shader that is coherent, is so for what a rule makes too. In a
module with the Vulkan memory model every read and write says that itself, and DXP does it. For one of the shader's own
it follows the shader's other reads and writes: when they are all in functions that get it as a parameter, that isn't
found, and a barrier is needed.

### Implicit levels

`ImageSampleImplicitLod`, `ImageSampleDrefImplicitLod` and `ImageQueryLod` compare the coordinate with that of the pixels
around, as the derivatives do. In a branch that the neighbors don't take the level isn't defined, and nothing reports that. With `replace`
the instruction is made where the replaced value was. `ImageSampleExplicitLod` works everywhere.

## What the host has to enable

`RecipeReport::added_capabilities` tells about those with a capability. The others don't show in the module:

| what a rule does | feature | capability |
|---|---|---|
| writes or atomics in a pixel shader | `fragmentStoresAndAtomics` | - |
| writes or atomics in a vertex, tessellation or geometry shader | `vertexPipelineStoresAndAtomics` | - |
| `Offset` | `shaderImageGatherExtended` | `ImageGatherExtended` |
| `MinLod` | `shaderResourceMinLod` | `MinLod` |
| calculates with 16 or 8 bit numbers in a module that only loads, stores and converts them, or has a constant of them | `shaderFloat16`, `shaderInt16`, `shaderInt8` | `Float16`, `Int16`, `Int8` |
| a UAV with the format `Unknown` | `shaderStorageImageReadWithoutFormat`, `shaderStorageImageWriteWithoutFormat` | `StorageImageReadWithoutFormat`, `StorageImageWriteWithoutFormat` |
| a UAV with samples | `shaderStorageImageMultisample` | `StorageImageMultisample` |
| `GLSL.InterpolateAtCentroid`, `GLSL.InterpolateAtSample`, `GLSL.InterpolateAtOffset` | `sampleRateShading` | `InterpolationFunction` |
| `AtomicExchange` on `R32f` | `shaderImageFloat32Atomics` | - |
| `AtomicExchange` on floats in a buffer of the shader, or in its shared memory | `shaderBufferFloat32Atomics`, `shaderSharedFloat32Atomics` | - |
| atomics on a `TypedBuffer` | the format feature `STORAGE_TEXEL_BUFFER_ATOMIC` | - |

Offsets have limits, `minTexelOffset` to `maxTexelOffset` (at least -8 to 7), and those of gathers `minTexelGatherOffset` to
`maxTexelGatherOffset`. DXP can't know them. The format of a texture that is
compared needs the feature `SAMPLED_IMAGE_DEPTH_COMPARISON`, which mostly means a depth format.
