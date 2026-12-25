# GLSL Shader Authoring Rules

> The rules from this guide, without the stories: [glsl-shaders.md](glsl-shaders.md).

Applies to: `**/*.glsl`

The engine compiles all GLSL through **shaderc → SPIR-V**, which imposes stricter rules than plain OpenGL GLSL. Follow these or compilation fails.

---

## 1. SPIR-V constraints

- **No bare non-opaque uniforms.** Every non-opaque `uniform` (`float`, `vec*`, `mat*`, `int`, …) must live inside a named UBO block: `layout(std140, binding = N) uniform BlockName { ... };`. A standalone `uniform mat4 u_Foo;` fails with *"non-opaque uniforms outside a block: not allowed when using GLSL for Vulkan"*.
- **Opaque types may be standalone.** Samplers, images, textures, subpass inputs: `layout(binding = N) uniform sampler2D u_Tex;` is fine.
- **No `gl_FragColor`.** Use explicit `layout(location = N) out` declarations.
- **No default-block interface variables.** All varyings need explicit `layout(location = N)`.
- **No implicit casts.** Use explicit constructors: `float(intVar)`, `vec3(1.0)` not `vec3(1)`.
- **A nameless block member may not reuse a name already at global scope.** Every UBO here is
  declared without an instance name, so its members land in the global namespace — and shaderc
  rejects a second one that collides: *"nameless block contains a member that already has a name at
  global scope"*. Padding is where this bites, because `_padding0` is the obvious name and several
  blocks in the same shader already use it. Give padding a block-specific name
  (`_pbrMaterialPad0`, not `_padding0`) whenever you add lanes to a block that shares a file with
  another. Adding the physical-material scalars to `PBRMaterialProperties` (issue #970) hit this in
  three shaders at once; it is a hard SPIR-V error, so it is invisible to every OpenGL test and
  fails only on the Vulkan arm.

- **A UBO block declared in two stages of one file must match FIELD FOR FIELD, member names
  included.** This is a cross-stage interface rule, and it is the one shader error `glslc` cannot
  show you: compiling each `#type` section on its own succeeds, and the failure arrives at LINK
  time as

  ```
  error: struct fields mismatch between shaders for uniform (named BlockName.BlockName_1)
  ```

  It bites precisely when you follow §3's advice and rename the members one stage does not read to
  the underscore-prefixed "deliberately unused" form. That form is for a block shared across
  *different shaders*; within ONE shader's two stages the declarations must be identical, so the
  fragment stage keeps `u_Model` even though only the vertex stage reads it. Symptom if you miss
  it: the pass runs, reports its draws, and changes not one pixel — a linked-program failure is
  logged once at compile time and never again.

- **`projection[1][1]` is NEGATIVE on Vulkan — `abs()` it before using it as a SCALE.** Vulkan's
  clip space has +Y downwards, so the engine uploads a projection whose `[1][1]` is negated there.
  A shader deriving a pixels-per-world-unit scale from it (`projection[1][1] * viewportHeight *
  0.5`) gets a negative scale on one backend only. The engine guards the same element the same way
  on the C++ side — `Renderer3D.h` stores `|cull projection[1][1]|`, `RenderPipeline.cpp` takes
  `std::abs` of it.

  **Both halves of this are silent.** It is invisible on OpenGL, where the sign is positive, and on
  Vulkan it produces no error, no VUID and no validation message — just a negative width that a
  later `clamp` turns into a discarded fragment. The groom strand pass lost its ENTIRE output on
  Vulkan this way (#1246) while reporting thousands of segments drawn; see
  [groom-strand-visibility.md](groom-strand-visibility.md) for the two-run shader bisect that
  localises this class of bug without reading code.

---

## 1a. A new `#extension` must be within the toolchain floor — check it before you commit

**Run `python scripts/check_shader_extension_floor.py` after adding any `#extension` directive.** It
asks `glslc` one question per extension every production shader declares, takes about a second, and
names the file and the diagnostic when one is rejected. The floor is **Vulkan SDK 1.4.357.0** /
shaderc `v2026.3` (ADR 0011 amendment (97)); the same script runs on the hosted CI toolchain in
`.github/workflows/shader-floor.yml` on every PR.

**The reason it needs its own step is that the toolchains in play are not the same age**, and the
newest one is the one you are typing on:

| where | shader toolchain |
|---|---|
| dev box, Windows CI, self-hosted Linux box | LunarG SDK 1.4.357.0 — shaderc `v2026.3`, glslang `168d452a`, SPIRV-Cross `vulkan-sdk-1.4.357.0` |
| hosted Linux CI | the same revisions, built from source by `.github/actions/setup-shader-toolchain-linux` (since #1139) |
| Ubuntu 24.04 apt, if anything ever falls back to it | `libshaderc-dev` 2023.8 + `glslang-dev` 15.1.0 (**~a year short**) + SPIRV-Cross 2021.01.15 (**~five years short**) |

**The compiler and the reflector are one floor, not two.** The engine reflects every module it
compiles (`VulkanShaderReflection`), so a newer glslang beside an older SPIRV-Cross does not fix
anything — it moves the failure from "will not compile" to `Currently no block to insert opcode.`
thrown out of SPIRV-Cross's `spirv_parser.cpp`, which reads like a corrupt module rather than a stale
package. That is measured, not hypothetical: it is what #1139's first fix attempt did. This is also
why the check above reflects what it compiles instead of stopping at a successful compile.

`GL_EXT_descriptor_heap` landed in glslang on 2026-01-22. It reached `master` in PR #1135 green on
every PR check, because same-repo PRs route the Linux sanitizer jobs to the self-hosted box and the
hosted arm — then on apt's toolchain — is reached only by the nightly. The nightly went red on all
three Linux jobs for a day and a half, ~4,000 tests into a two-hour build, reporting
`'descriptor_heap' : unrecognized layout identifier` against a line in an include file. Every word of
that reads like a shader bug.

**That particular blind spot is now closed twice over**, and it is worth knowing which half does
what. `shader-floor.yml` is the guard: it runs on every PR, on the hosted toolchain, and asks
`glslc` one question per declared extension — so an extension that outruns the floor is red on the
PR rather than on the next nightly. And since
[#1219](https://github.com/drsnuggles8/OloEngineBase/issues/1219) the *sanitizer* asymmetry is
smaller too: UBSan and TSan default to hosted, so on any PR where the sanitizer jobs run at all —
they are gated on the `native` paths filter — two of the three Linux arms exercise the hosted
shader toolchain on the PR itself. Neither half replaces raising the floor when a shader
genuinely needs a newer extension — they only make the failure arrive early and legible.

**Raising the floor is four literals that must move together**: `setup-vulkan`'s `version`,
`setup-shader-toolchain-linux`'s `shaderc-version` and `spirv-cross-version`, and
`ShaderToolchainFloor.h`'s `kMinimumVulkanSdk` / `kMinimumShadercTag`. Moving one splits the arms
silently. Take the SPIRV-Cross tag from the same SDK release as glslang's — both repos cut
`vulkan-sdk-<version>` tags for exactly this.

**Do not gate an extension behind an `#ifdef` to make an old toolchain compile.** A material shader
that loses its heap declarations samples nothing — a wrong image, produced quietly. The engine
refuses instead, at configure time and again per shader, and counts the refusals.

---

## 2. File structure

One `.glsl` file contains multiple stages separated by `#type` markers:

```glsl
#type vertex
#version 460 core
// vertex stage...

#type fragment
#version 460 core
// fragment stage...
```

Supported stages: `vertex`, `fragment` (or `pixel`), `tess_control` (or `tesscontrol`), `tess_evaluation` (or `tesseval`), plus the **Vulkan-only** `task` and `mesh` (VK_EXT_mesh_shader, issue #813). A file with task/mesh stages compiles only through the Vulkan tier and must only be loaded behind `RenderCommand::SupportsMeshShaders()` — `OpenGLShader` rejects those markers with an error (`VirtualMeshletGBuffer.glsl` is the worked example, loaded solely by `VirtualGeometryPass` under that gate).

---

## 3. UBO blocks (std140)

All UBO blocks use `layout(std140, binding = N)`. Block names and members follow established conventions — match `OloEngine/src/OloEngine/Renderer/ShaderBindingLayout.h` exactly:

| Binding | Block | Key members |
|---|---|---|
| 0 | `CameraMatrices` | `u_ViewProjection`, `u_View`, `u_Projection`, `u_CameraPosition` |
| 1 | `LightProperties` | direction, color, intensity, shadow params |
| 2 | `PBRMaterialProperties` | base colour, roughness, metallic, emission, per-material heap offsets |
| 3 | `ModelMatrices` | `u_Model`, `u_Normal`, `u_EntityID` |
| 4 | `AnimationMatrices` | bone matrices array |
| 5 | `MultiLightBuffer` | light array for multi-light passes |
| 6 | `ShadowData` | CSM + spot/point shadow VP matrices |
| 9 | `SSAOParams` | radius, bias, intensity, sample count |
| 10 | `TerrainData` | height scale, layer tiling, tessellation |
| 11 | `BrushPreview` | brush position, radius, color |
| 12 | `FoliageParams` | wind influence, sway, tint |
| 13 | `SnowParams` | snow accumulation settings |
| 14 | `SSSParams` | subsurface scattering params |
| 15 | `WindData` | global wind direction, speed, gusts |
| 16 | `SnowAccumulation` | height/slope thresholds |
| 17 | `FogData` | fog mode, density, color, scattering |
| 18 | `PrecipitationData` | rain/snow particle settings |
| 19 | `PrecipitationScreen` | screen-space precipitation |
| 20 | `FogVolumeData` | volumetric fog boxes |
| 21 | `DecalData` | decal projection transforms |
| 22 | `LightProbeData` | SH probe volume params |
| 23 | `WaterParams` | wave params, colors, visual settings |

### std140 padding rules

- `vec3` occupies 16 bytes (same as `vec4`). Always pad or use `vec4`.
- A scalar after a `vec3` starts at the next 16-byte boundary — add an explicit padding float,
  named for its block (`float _pbrMaterialPad0;`) rather than the generic `_padding0`; see §1 for
  why a bare `_paddingN` can collide across two nameless blocks in the same shader.
- Arrays of scalars: each element rounds up to 16 bytes.
- Struct total size must be a multiple of 16 bytes.
- **C++ struct layout in `ShaderBindingLayout.h` must match exactly.**

### Naming

- Block names: PascalCase (`ModelMatrices`, `CameraMatrices`).
- Members: `u_` prefix (`u_ViewProjection`, `u_Model`).
- Padding fields: name them for their block — `_<block>PadN` (`_pbrMaterialPad0`). A bare
  `_paddingN` / `_padN` is fine only where the block is the shader's sole padded block, and it stops
  being fine the moment a second one arrives: these blocks are nameless, so their members share the
  global namespace and shaderc rejects the duplicate (§1).
- **The leading underscore is load-bearing, not just style.** A shader that
  only needs a subset of a shared block's fields and renames the rest to a
  placeholder (`_camera_pad_view`, `_foliagePad0`, `_vdPad0`, …) is telling
  `ShaderUBOSizeConsistencyTest`'s `CrossShaderUBOMemberOffsetsAgree` (#847)
  that this shader deliberately never reads that byte — the test compares
  std140 offsets across every shader sharing a block name and only flags a
  conflict when two *non*-underscore (real) names claim the same offset. A
  placeholder named without the leading `_` reads as real data drift and
  fails that test; a genuinely unused real-sounding name left over from a
  copy-paste (`VirtualMeshShadowDepth.glsl`'s `u_VirtualViewportWidth` before
  its #847 cleanup) is exactly the false trail it's meant to prevent.

---

## 4. MRT output (forward pass)

All forward-rendered geometry outputs **five render targets**:

```glsl
layout(location = 0) out vec4 o_Color;       // RGBA16F — final shaded color
layout(location = 1) out int  o_EntityID;    // R32I   — entity ID for editor picking
layout(location = 2) out vec2 o_ViewNormal;  // RG16F  — octahedral view-space normal (SSAO input)
layout(location = 3) out vec2 o_Velocity;    // RG16F  — screen-space motion vector (TAA / motion blur)
layout(location = 4) out vec4 o_SkinDiffuse; // RGBA16F — skin diffusion hand-off (issue #1241)
```

Omitting `o_EntityID` breaks editor selection. Omitting `o_ViewNormal` breaks SSAO.
Omitting `o_Velocity` ghosts moving objects under TAA and drops per-object motion blur.

**Omitting `o_SkinDiffuse` puts GARBAGE on the screen.** An MRT output a shader leaves alone is
*undefined*, not zero — so a shader that renders into the scene framebuffer and does not write
location 4 hands `SkinDiffusion.glsl` whatever was in the register, and that gets blurred and added
into scene colour. Every shader that renders into the scene framebuffer writes it, and one that
never shades skin writes the "no diffusion here" code:

```glsl
o_SkinDiffuse = vec4(0.0);
```

Write it **first in `main()`** if the shader has a `return` before its other outputs are assigned
(`Decal.glsl` does). A shader that `discard`s needs nothing: a discarded fragment writes no
attachment at all.

A shader that CAN shade skin fills it through `oloSkinDiffusionOutput` (include/PBRCommon.glsl);
`PBR_MultiLight{,_Skinned}.glsl` are the worked examples. The encoding is in
`include/SkinDiffusionCommon.glsl` and the feature is [skin-diffusion.md](../guides/skin-diffusion.md).

The `Renderer2D_*` shaders are the exception, and only because `UICompositeRenderPass` binds them a
three-attachment draw-buffer list — an output not in the bound list goes nowhere. Do not take that
as licence: a new shader in the SCENE pass writes all five.

Octahedral encoding for normals:

```glsl
vec2 octEncode(vec3 n)
{
    n /= (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z < 0.0)
        n.xy = (1.0 - abs(n.yx)) * sign(n.xy);
    return n.xy * 0.5 + 0.5;
}
```

---

## 4a. Motion vectors / velocity buffer (G-Buffer RT3 / forward attachment 3)

Per-object screen-space velocity is written by every opaque geometry shader
(`PBR_GBuffer*.glsl` deferred, `PBR_MultiLight*.glsl` forward) and consumed by
TAA (`PostProcess_TAA.glsl`) and motion blur (`PostProcess_MotionBlur.glsl`).

Store the current UV minus the previous UV with the TAA jitter removed.

```glsl
vec2 ndcCurr = v_ClipPosCurr.xy / v_ClipPosCurr.w;
vec2 ndcPrev = v_ClipPosPrev.xy / v_ClipPosPrev.w;
vec2 velocity = oloVelocityFromNdc(ndcCurr, ndcPrev);
```

Project the instance's `PrevTransform` with `u_PrevViewProjection` from
`CameraMatrices` (binding 0, `include/CameraCommon.glsl`). Both use the current
render origin. The previous projection at binding 8 takes absolute world
positions and can saturate velocity on stationary geometry far from the origin.
Skinned meshes also need the previous bone pose. Seed new geometry's previous
pose from its current pose.

Three gotchas for any **consumer** of this buffer:

- **It is geometry-only.** Background / sky pixels are never written, so they keep
  the buffer's clear value (zero). A consumer that wants *camera* motion on the
  background (e.g. motion blur streaking the sky as the camera turns) must
  depth-gate: where `depth == 1.0` (far plane), fall back to camera-only
  reconstruction (`InverseViewProjection` + `PrevViewProjection` from binding 8)
  instead of sampling the velocity buffer.
- **It carries NO TAA jitter** (#1552). Both `u_ViewProjection` and
  `u_PrevViewProjection` bake in their frame's Halton jitter, so every writer
  takes it out: `oloVelocityFromNdc` where the camera block is in scope,
  `oloUnjitterClip` in the vertex stage otherwise. Static geometry writes zero.
  A new writer that differences two jittered positions raw puts up to a pixel
  of false motion into every temporal resolve
  ([velocity-convention.md](velocity-convention.md)).
- **Gate optional velocity with a flag, don't assume it exists.** Forward and
  deferred both produce it today, but pass a `hasVelocity` flag (TAA's
  `TAAParams`, motion blur's `MotionBlurParams` at binding 42) so a path without
  a velocity buffer degrades to camera-only reconstruction rather than reading an
  unbound sampler.

---

## 5. Texture bindings

Use explicit `layout(binding = N)` — **never** `glUniform1i` for sampler assignment.

| Binding | Name | Type |
|---|---|---|
| 0 | `u_DiffuseMap` | `sampler2D` |
| 1 | `u_SpecularMap` | `sampler2D` |
| 2 | `u_NormalMap` | `sampler2D` |
| 3 | `u_HeightMap` | `sampler2D` |
| 4 | `u_AmbientMap` | `sampler2D` |
| 5 | `u_EmissiveMap` | `sampler2D` |
| 6 | `u_RoughnessMap` | `sampler2D` |
| 7 | `u_MetallicMap` | `sampler2D` |
| 8 | `u_ShadowMap` | `sampler2DArrayShadow` |
| 9 | `u_EnvironmentMap` | `samplerCube` |
| 10–12 | `u_UserTexN` | user-defined |

Slots 13–31 are reserved for shadows, terrain layers, post-process, wind field, etc. — consult `ShaderBindingLayout.h` before assigning.

### 5a. The heap-bindless alternative — opt-in, and `SSAO.glsl` is the worked example

Issue #691 added a second way to reach a texture. It is **off by
default** (`OLO_RHI_BINDLESS=1` enables it) and only shaders that opt in take
it, so the rule for an unrelated shader is still: keep writing
`layout(binding = N)`.

To convert one, wrap the declarations and leave the body alone:

```glsl
#include "include/BindlessHeap.glsl"

#ifdef OLO_BINDLESS
#define u_DepthTexture OLO_HEAP_TEX_2D(19)   // TEX_POSTPROCESS_DEPTH
#define u_NoiseTexture OLO_HEAP_TEX_2D(21)   // TEX_SSAO_NOISE
#else
layout(binding = 19) uniform sampler2D u_DepthTexture;
layout(binding = 21) uniform sampler2D u_NoiseTexture;
#endif

// …every `texture(u_DepthTexture, uv)` below is UNCHANGED.
```

and on the C++ side swap `context.BindTexture(SLOT, tex)` for
`context.BindTextureOrHeapOffset(SLOT, tex, lifetime[, sampler])`, then call
`context.FlushHeapOffsets()` once before the draw.

**The `TEX_*` number is the whole trick.** `OLO_HEAP_TEX_2D` takes the *slot
constant*, not an offset, and looks it up in the shared offset table the pass
just wrote. So both variants name the same constant and cannot disagree about
which texture is which — and the body stays byte-identical, which is what makes
a conversion reviewable. What disappears is the bind call, not the number.

**Pick the lifetime deliberately** — it is the one judgement per site.
`FrameTransient` for anything graph-owned (attachments, pooled targets), which
retires at the frame boundary so a held offset reports stale; `Persistent` for
pass- or asset-owned textures, whose offsets are memoised and stable.

**The constraint that shapes all of this.** A shader whose bindless branch is
active cannot travel the normal compile path at all. §1's pipeline runs GLSL
through `shaderc` targeting **Vulkan** first, and `GL_ARB_bindless_texture` is a
GLSL-only extension predating SPIR-V with no representation in that environment
— so it is rejected at the first hop, not degraded. The engine therefore
compiles the bindless variant through `glShaderSource` on the original GLSL
(`OpenGLShader::CreateProgramFromRawGLSL`), bypassing SPIR-V and SPIRV-Cross,
and with them the SPIR-V cache tiers and the reflection the binding-validation
tests read. The linked-program (`.pgr`) cache still works, under a
variant-keyed filename.

`BindlessShaderPipelineTest` pins this and fails if it ever changes — including
if it changes to *yes*, because that would delete a whole compile route.

Practical rules:

- `include/BindlessHeap.glsl` is **inert without `OLO_BINDLESS`**, so including
  it costs a shader nothing on the default path, and `ShaderCompilationTest`
  keeps compiling that path through the Vulkan target as usual.
- Do **not** write `#extension GL_ARB_bindless_texture` in a `.glsl` yourself —
  not even inside the `#ifdef`. The engine injects it right after `#version`,
  because GLSL requires `#extension` to precede every non-preprocessor token and
  that would otherwise dictate where your `#include` may sit.
- The five SPIR-V-reading shader tests still cover a converted file's **shared**
  declarations via the default variant; only the bindless branch is unvalidated
  by them, which is why the GPU test drives the real seam instead.
- **One source file CAN carry both variants** behind `#ifdef OLO_BINDLESS`.
  Verified: with the define absent the `#extension` line is preprocessed away
  before glslang sees it, so the slot-based variant compiles through the normal
  Vulkan-SPIR-V path from the very same file. What cannot be shared is the
  *compiled artefact* — two programs, two caches, two compilers — not the
  source. (An earlier version of this section said "a second shader, not a
  `#ifdef`", which overstated the cost: it is one file, two builds.)
- A useful consequence of the `#ifdef` form: the SPIR-V-reading tests
  (`ShaderReflectionBindingTest`, `ShaderUBOSizeConsistencyTest`,
  `ShaderStageInterfaceTest`, `ShaderStageContractTest`,
  `ShaderCrossConsistencyTest`) still cover the file's shared parts — UBO
  layouts, stage interfaces, the math — through the default variant. Only the
  bindless branch's own declarations go unvalidated.

### 5b. Storage images through the heap — three things differ, and each is forced

`imageLoad`/`imageStore` bindings go through the same heap, but they are a
**different descriptor kind** (issue #691 bucket 3, ADR 0011 amendments
(26)–(29)), and the recipe is not the sampler one with a different macro name.

```glsl
#include "include/BindlessHeap.glsl"

#ifndef OLO_BINDLESS
layout(r32f, binding = 0) uniform writeonly image2D u_Output;
#endif

void main()
{
#ifdef OLO_BINDLESS
    OLO_HEAP_IMAGE(r32f, writeonly, image2D, u_Output, 0);
#endif
    imageStore(u_Output, coord, value);   // <- byte-identical either way
}
```

and on the C++ side `RenderCommand::BindImageTexture(unit, tex, mip, layered,
layer, access, format)` becomes `HeapBinding::BindImageOrOffset(...)` with the
same arguments plus a lifetime, followed by `HeapBinding::FlushOffsets()`.

**1. The macro DECLARES; it is not an expression.** A sampler macro can be
`#define u_X OLO_HEAP_TEX_2D(19)` because a sampler constructor is an expression.
An image carries a format layout qualifier, which belongs to a *declaration*, and
an image initialised from a buffer read is not a constant expression — so it
cannot live at file scope. The declaration therefore moves **into the function
that uses the image**. In `HZB.comp` that is `WriteMip()`, not `main()`; a local
in `main()` would not be visible to the helper. The body still does not change,
which is the property that keeps a conversion reviewable.

**2. The memory qualifier travels too — but `readonly` is NOT passable.**
`writeonly` and `coherent` change what the compiler may assume, so they are the
macro's second argument. Pass `OLO_HEAP_IMAGE_RW` when the bindful declaration
had none — an empty macro argument is legal but not uniformly implemented across
GLSL preprocessors.

`readonly` is the exception and it is a hard one: the macro **declares and
initialises a local**, and initialising a `readonly` variable is a write, so the
compiler rejects it (`error C7504`). Four compute shaders silently fell back to
the slot-based program before this was diagnosed; the bindless route declines
quietly by design, so the only symptom was the absence of the "bindless route"
log line.

**But that is a rule about the MACRO ARGUMENT, not about the conversion.** The
fix is to widen the bindless arm to `OLO_HEAP_IMAGE_RW` while the slot arm keeps
`readonly` — the two live in mutually exclusive `#ifdef` branches, so they may
disagree about the qualifier as long as they agree about the image:

```glsl
#ifndef OLO_BINDLESS
layout(rgba32f, binding = 0) readonly uniform image2DArray u_Spectra;
#endif
void main()
{
#ifdef OLO_BINDLESS
    OLO_HEAP_IMAGE(rgba32f, OLO_HEAP_IMAGE_RW, image2DArray, u_Spectra, 0);
#endif
```

`Ocean_Assemble.comp` and `Ocean_FFTButterfly.comp` are the worked examples and
both take the bindless route. What you give up is the compiler's read-only
assumption, not the conversion; the backend's residency widening (amendment (28))
already makes a read-write-resident handle safe to read. An earlier version of
this section said a read-only image "stays on the slot path", which reads as
"abandon the conversion" and left work on the table.

**3. The number is an IMAGE UNIT, not a `TEX_*` slot.** GL image units and
texture units are separate namespaces that both start at zero, so the offset
table reserves a disjoint region and the macro rebases by
`ShaderBindingLayout::HEAP_IMAGE_SLOT_BASE`. Both sides apply the base from that
one constant, so amendment (25)'s "the two variants cannot disagree" property
holds. Without the rebase, image unit 0 and `TEX_DIFFUSE` collide and each
renders the other's resource.

Two more rules that already cost debugging time:

- **Bind the shader BEFORE the image.** The seam asks
  `Shader::IsBoundProgramBindless()` to decide between writing an offset and
  issuing a bind, and that flag describes the program *in flight*. An image bound
  first silently takes the fallback path even with the heap on. Two call sites
  (`TerrainErosion`, `VirtualGeometryPass`'s colorize) had to be reordered.
- **A ping-pong needs a flush per iteration.** `FluidSmooth` and `GTAO_Denoise`
  swap source and destination every pass, so a flush hoisted out of the loop
  publishes only the final pair.

**Check that the name is not ALSO declared in an include before converting it.**
`#define u_X OLO_HEAP_TEX_2D(N)` rewrites *every* occurrence of that token in the
translation unit — including the `layout(binding = N) uniform sampler2D u_X;` in
a shared header, which becomes syntactic garbage. `DDGI_Relight.glsl` hit this:
it declares `u_ShadowMapCSMRaw` / `u_ShadowAtlasRaw` itself *and* includes
`DeferredLightingShared.glsl`, which declares them too under a different guard.
The bindless build failed and fell back **silently** — the only visible trace was
a `.bindless.failed.glsl` dump, which is why
`AssetContentValidity.AllCacheFilesMatchKnownPattern` catching a stray cache file
is load-bearing rather than housekeeping.

So the check before converting a declaration is
`grep -rn "<name>" assets/shaders/include/`. If a header owns it too, leave that
input on the slot path and convert the rest — §5a's "a shader can be moved input
by input" is what makes this cheap, and `PostProcess_Fog.glsl` is the worked
example (converted for depth + froxel, still binding `TEX_SHADOW` conventionally).

Check the **transitive** tree, not the direct includes. `FroxelFogScatter.comp`
declares `u_ShadowMapCSM` / `u_ShadowAtlas`, which `DeferredLightingShared.glsl`
and `ForwardPlusCommon.glsl` also declare — the exact shape that broke
`DDGI_Relight` — but neither header is reachable from its includes
(`FogCommon`, `FogVolumeCommon`, `AtmosphereShading`, none of which include
anything), so it owns both names outright. The answer was "safe", and it was only
knowable by walking the tree.

### 5c. Once a shader is PARTLY converted, the two sides can no longer move separately

The rule above ("a shader can be moved input by input") is about the *shader*.
This is the constraint it puts on the **C++**, and it is the easiest way to break
a working pass:

> **The unit of conversion is a C++ bind AND its declaration, together.**

`WantsBindlessVariant()` is a property of the whole program, not of one input. So
the moment a shader converts *any* input, it builds as the bindless variant and
`Shader::IsBoundProgramBindless()` is **true** for every bind issued while it is
in flight. A `BindTextureOrOffset` for an input whose declaration is still
`layout(binding = N)` therefore records an offset and issues **no bind** — that
sampler is left unbound and reads black.

`FroxelFogScatter.comp` was exactly this: its output image had been converted
(bucket 3) while its three shadow/history samplers had not, so converting
`VolumetricFogPass`'s C++ binds alone would have silently unbound them. Both
moved in the same change.

The reverse pairing is the older, gentler failure: a converted *shader* whose C++
still calls plain `BindTexture` reads offsets nobody wrote. That one is loud (a
black or plainly wrong frame). The direction described here is the quiet one,
because the pass keeps rendering and only the newly-unbound input goes dark.

**This hazard did not exist while only 11 shaders were converted and each was
converted whole.** It applies to every partly-converted file, and there are now
~30 of them.

#### It is now machine-checked, because the prose rule did not hold

`BindlessShaderPipeline.NoBindlessRouteShaderKeepsASlotBasedSamplerDeclaration`
scans every shader on the bindless route and fails on any sampler declaration
that survives with `OLO_BINDLESS` defined. The one exception it allows is a slot
bound through `PublishTextureOffsetAndBind`, which stages an offset **and**
always binds — that is what the DDGI atlases use, so their slot-based readers
keep working.

The test exists because this section, worked example and all, was already
written when `Terrain_Depth.glsl` was converted **one line at a time**:
`u_TerrainHeightmap` got a correct `#ifdef`/`#else` pair and `u_SnowDepthMap`,
declared on the very next line, did not. Snow deformation then read zero under
`OLO_RHI_BINDLESS=1` — and the entire suite stayed green **in both
configurations**, because the failure is invisible to anything that does not
compare them.

Two things generalise past this bug:

- **A test that compares two frames in the SAME configuration cannot see a
  defect that affects both frames equally.** `WorldOriginRebaseVisualEvidence`
  moved 1.413 → 5.861 and that number was twice mis-diagnosed (as sampler state,
  then as raw-GLSL float codegen) before anyone compared **across** configs and
  found RMSE 78.8 with mean luminance halved. Bisect by probing values out
  through `o_Color` and *reading the pixels*; the scalar the test reports is a
  summary, not evidence.
- **Whether a shader is on the route is decided by a text search**, so it must
  measure code rather than prose. `WantsBindlessVariant` now blanks comments and
  matches `OLO_BINDLESS` as a whole identifier — before, a comment saying "not
  OLO_BINDLESS converted" would have rerouted the shader and silently unbound
  every sampler it declares, and `include/BindlessHeap.glsl`'s own
  `#ifndef OLO_BINDLESS_HEAP_GLSL` guard matched as a substring.

### 5c-bis. Vulkan-only builtins — two are bridged, two are still blockers

The bindless route feeds your original GLSL straight to `glShaderSource`,
skipping shaderc **and SPIRV-Cross**. That is usually just a cache/reflection
trade (§5a) — but SPIRV-Cross is also what *translates Vulkan spellings into GL
ones*, and without it the Vulkan builtin reaches the GL compiler verbatim:

```text
error C7531: global variable gl_InstanceIndex requires
             "#extension GL_KHR_vulkan_glsl : enable" before use
```

Renaming in the `.glsl` is not an option either way: the default path targets
Vulkan, where the GL spellings do not exist. The shader genuinely needs both.

**So `CreateProgramFromRawGLSL` now does the translation itself**, applying
SPIRV-Cross's own substitutions as a text pass over the source before handing it
to the driver:

| Vulkan spelling | rewritten to | note |
|---|---|---|
| `gl_InstanceIndex` | `gl_InstanceID` | **not** `gl_InstanceID + gl_BaseInstanceARB` — see below |
| `gl_VertexIndex` | `gl_VertexID` | |

A shader naming only these two is therefore **convertible**.
`Particle_Billboard_GPU.glsl` was the standing example of the old blocker and is
converted today.

**`gl_BaseInstance` and `gl_BaseVertex` are still blockers** — nothing rewrites
them, so a shader naming either stays slot-based. Check before converting:

```bash
grep -nE "gl_BaseInstance|gl_BaseVertex" <shader>
```

**Why the base-instance term is deliberately dropped.** SPIRV-Cross literally
prints `gl_InstanceID + SPIRV_Cross_BaseInstance`, and an earlier version of the
shim copied that. But SPIRV-Cross guards the term:

```text
#ifdef GL_ARB_shader_draw_parameters
#define SPIRV_Cross_BaseInstance gl_BaseInstanceARB
#else
uniform int SPIRV_Cross_BaseInstance;   // never set
#endif
```

and the engine's SPIR-V → GL path does not enable that extension, so every
existing draw effectively indexes with `gl_InstanceID + 0`. Adding the real base
instance made this route disagree with the slot path about which instance a
vertex belongs to, and every `u_Model` / `u_Normal` / `u_PrevModel` in
`InstanceBlock_Vertex.glsl` reads `instances[gl_InstanceIndex]` — so transforms
and normals came from the wrong entry.

The rule: **match what the engine's other path actually COMPILES TO, not what the
translator prints in the abstract.**

**Leaving a shader unconverted stays safe and costs nothing else.** The seam
forks per program, so a non-bindless program takes the fallback and gets a real
bind — the same shape as `Skybox.glsl` and `DDGI_Relight.glsl`.

**A failed bindless build fails silently, by design.** It degrades to the slot
path with only an error log and a `.bindless.failed.glsl` dump, so the suite
stayed green at 5419/1 in both configurations while one shader was quietly not
converted. Counting those dumps is what caught it — see §4e of
rhi-abstraction-boundary.md.

### 5d. A heap handle carries no type — pick the matching sampler macro

`g_OloResourceHeap[offset]` is a bare `uvec2`. `sampler2D(h)` and `isampler2D(h)`
are two different *reinterpretations* of the same bits, so reading an `R32I`
entity-ID target through the float macro compiles cleanly and returns garbage.
There is no diagnostic for getting this wrong.

`JumpFlood_Init.glsl` samples the entity-ID buffer and therefore needs
`OLO_HEAP_TEX_2D_INT` (`isampler2D`), not `OLO_HEAP_TEX_2D`. Match the macro to
the declaration you are replacing, exactly as you match `OLO_HEAP_IMAGE`'s format
qualifier to the CPU side's `RHI::Format`.

Only the macros actually used exist in `BindlessHeap.glsl`, deliberately: an
unused macro there is dead code that can be wrong for years, which is exactly how
`uvec4 g_OloHeapOffsets[16]` survived while the engine wrote 18. Add the sibling
form when a shader needs it, not in anticipation.

**Do NOT convert a G-Buffer shader's images.** The bindless route produces no
SPIR-V and therefore never runs `Reflect()`, so `m_IsDeferredCapable` stays false
and the shader is misrouted into the forward-overlay fallback.
`CreateProgramFromRawGLSL` detects and errors on this; `VirtualMeshGBuffer.glsl`
is deliberately left on the slot path for that reason.

The exact constructor spelling the macro uses is pinned against a live driver by
`BindlessHeapGpuTest.TheImageConstructorSpellingTheHeaderUsesIsAcceptedByTheDriver`,
which probes the alternatives and reports which ones work — so if it ever has to
change, the test says what to change it to.

### 5e. Every sampler-declaring shader is converted or a RECORDED decision

`BindlessShaderPipeline.EveryShaderIsOnTheRouteOrExplicitlyExcluded` fails on a
shader that declares a sampler or image, is not on the bindless route, and
carries no reason. Adding one leaves you two options and no third:

- convert it (§5a, moving its C++ bind in the **same** change per §5c), or
- add it to `kSlotBasedByDesign` in that test with the reason it stays.

**A slot-based shader is not a bug.** The seam forks per program, so an
unconverted one gets a real bind and renders correctly — which is exactly the
problem the test solves: "left slot-based on purpose" and "nobody got to it" look
identical from outside, so without the table the sweep has no end condition.

Four reasons are already recorded, and they are different enough that reusing one
for the wrong case would be a mistake:

| reason | what it looks like | the tell |
|---|---|---|
| shared `include/` header | `AtmosphereShading`, `CloudscapeCommon`, `DDGICommon`, `WindSampling`, `VirtualDebugViz` | its own `#ifdef OLO_BINDLESS` **is** the route opt-in token, so converting a declaration there drags every includer onto the raw-GLSL route and unbinds all of THEIR slot-based samplers |
| no reserved null for the target | `DeferredLighting_MSAA` (`sampler2DMS`) | §5d's rule with no macro to satisfy it: an unset input has nowhere type-correct to land |
| bindless replaces the mechanism | `Renderer2D_Quad` | a 32-element sampler array + a 32-case switch; the real conversion is a per-quad heap offset in the vertex format, not a declaration wrap. Its sibling `Renderer2D_Text` IS converted — same bind loop, ordinary samplers |
| harness fixture | everything under `tests/` | driven outside the render graph inside `ScopedSlotBasedShaders`, whose comment explains why the heap's frame-scoped lifetimes have no frame here |

The first row is the one to check before reaching for the others. A shared
header's slot has to be **bound unconditionally** instead — through
`HeapBinding::PublishTextureOffsetAndBind`, or a direct `Texture::Bind()` that
never consults the seam — and that binding is what `SlotAlwaysReceivesARealBind`
in the same test enumerates. An entry there without one of those two mechanisms
turns the allowlist into a way to silence the test.

**Before converting, check who binds the slot, not just what declares it.** A
`Texture::Bind(slot)` call is the same act as `RendererAPI::BindTexture` and the
seam never sees it, so a shader whose inputs arrive that way reads an offset
nobody staged — a black frame with no diagnostic. That was true of seven shaders
(the IBL bake set, `Impostor_Bake`, `MaterialPreview`) until their C++ moved onto
the seam in the same change. `grep -nF -- "->Bind(" <the file that draws it>` is the
check; the ratchet counter cannot make it for you (ADR 0011 amendment (36)).

**You no longer have to think about wrap or filter — but know why.** A descriptor
bakes the sampler in, so a converted shader could easily sample differently from
an unconverted reader of the same texture. `RHI::SamplerDesc{}` therefore means
*inherit the texture object's state*, and the heap backend mints those views with
`glGetTextureHandleARB` so the two are identical by construction. Pass a real
`SamplerDesc` only when your pass genuinely wants something the texture does not
have — `HeapBinding::ShadowDepthSampler()` is the worked example, SSAO's
`Nearest`+`Repeat` noise the other.

It reads as trivia until you see the bill for getting it wrong: a struct default
of `ClampToEdge` turned `Water.glsl`'s tiled FFT field into flat terraces, and
"fix the default to `Repeat`" then broke the terrain arrays, which are
`ClampToEdge`. An integer texture is worse than either — GL treats `LINEAR` on an
integer format as *incomplete* and it samples as **zero**, on Mesa but not NVIDIA.
See ADR 0011 amendment (38).

### 5f. The Vulkan backend (#691): your declarations survive; only a vertex stage changes

The Vulkan backend consumes the same `.glsl` files through its own shaderc
tier (`vulkan_1_4`, compiled with **`OLO_VULKAN=1`** defined — a different
macro from `OLO_BINDLESS`, which belongs to the GL raw-GLSL route and is never
set here). The rules, in decreasing order of how often you'll need them:

1. **Do NOT rewrite UBO, SSBO or sampler declarations for Vulkan.** The
   root-data model (ADR 0011 §4, amendment (50)) maps your existing
   `layout(binding = N)` declarations at PIPELINE creation:
   a buffer block's GPU address and a texture's heap-slot index travel in a
   per-draw root struct, and the driver-side binding mappings read them from
   there. Which bytes feed binding 7 is C++'s decision; the shader is
   backend-neutral. (This is §5a's "both variants name the same constant"
   property with the fork moved out of GLSL entirely.)

2. **A vertex stage that consumes attributes needs an `OLO_VULKAN`
   vertex-pulling branch.** The Vulkan pipeline has no vertex-input state
   (ADR 0011 §5) — attributes don't exist. Wrap the stage:

   ```glsl
   #ifdef OLO_VULKAN
   layout(std430, binding = 57) readonly buffer OloVertexPull { float v[]; } b_Vertices;
   layout(location = 0) out vec2 v_TexCoord;
   void main()
   {
       int base = gl_VertexIndex * 5;             // floats per vertex = your stride / 4
       vec3 position = vec3(b_Vertices.v[base + 0], b_Vertices.v[base + 1], b_Vertices.v[base + 2]);
       v_TexCoord = vec2(b_Vertices.v[base + 3], b_Vertices.v[base + 4]);
       gl_Position = vec4(position, 1.0);
   }
   #else
   /* the attribute version, unchanged */
   #endif
   ```

   **Binding 57 is reserved engine-wide for the vertex-pull buffer** — the
   root struct carries its device address. Read the same interleaved stream
   the attribute path consumes (same stride, same field order), indexed by
   `gl_VertexIndex`. `PostProcess_FXAA.glsl` is the worked example, pinned
   end-to-end by `VulkanShaderPipeline.FxaaGoldenPassRendersCorrectlyOnVulkan`
   (bit-identical to the GL golden).

3. The fragment/compute **body never changes**, and heap access needs no GLSL
   at all on this backend — no `BindlessHeap.glsl`, no `#extension`. Sampler
   state is embedded per pipeline C++-side for now (linear/clamp-to-edge
   default for post-process reads).

4. The Vulkan SPIR-V caches under `.cached_vulkan14.<stage>`; the GL path's
   shared tier is `.cached_vulkan12.<stage>` (ADR 0011 §3(b) — the target env
   is part of the filename so the two tiers can't cross-load).

---

## 6. SSBO bindings (std430)

```glsl
layout(std430, binding = N) buffer BufferName { ... };
```

Slots 0–8 are claimed (particles, DDGI probe aux at 6, light probes, snow deformers, indirect draw),
and every slot must stay below `ShaderBindingLayout::SSBO_BINDING_LIMIT` (80, Mesa's cap; see
[ssbo-binding-cap-is-80-on-mesa.md](ssbo-binding-cap-is-80-on-mesa.md)). The C++ constant is the
authority for which slot is whose.

---

## 6a. Instancing is shader-transparent — don't write a separate `*_Instanced` variant

Every mesh-rendering vertex/fragment stage — forward (`PBR_MultiLight*.glsl`) and
deferred (`PBR_GBuffer*.glsl`) alike — reads its per-draw model transform from the
`InstanceData[]` SSBO at `layout(std430, binding = 15)` via
`include/InstanceBlock_Vertex.glsl` (vertex stage, indexed by `gl_InstanceIndex`)
and `include/InstanceBlock.glsl` (fragment stage, indexed by the flat
`v_InstanceIndex` varying forwarded by `OLO_INSTANCE_FORWARD()`). A non-instanced
draw uploads a length-1 buffer and `gl_InstanceIndex` is always 0, so the exact
same shader binary handles both `glDrawElements` and
`glDrawElementsInstanced`/indirect-instanced draws with zero source changes.

Practical consequence (issue #515): when an instanced submission path picks the
wrong *existing* shader (e.g. always falling back to the forward default instead
of routing PBR materials to `PBRGBufferShader` on the Deferred path), the fix is
pure C++ shader-selection routing in `Renderer3DMeshSubmission.cpp` — mirror the
non-instanced `DrawMesh` routing logic exactly. Do **not** reach for a new
`PBR_GBuffer_Instanced.glsl` variant (the way `PBR_GBuffer_Skinned.glsl` exists
for skinning, which *does* need new vertex-stage bone-palette logic); the
existing `PBR_GBuffer.glsl` is already instancing-capable and adding a
duplicate variant would just be two copies of the same fragment logic to keep in
sync.

**A fragment program that shades an instanced mesh applies the instance's colour:**
`albedo *= instances[v_InstanceIndex].Color.rgb;` straight after the base colour is resolved. The
four PBR programs do. The lane is `(1, 1, 1, 1)` on every draw that authored none, so the multiply
changes no frame that has no tint. Its alpha is not applied anywhere, and a producer that brings one
reports it (`CountInstancesWithIgnoredAlpha`), because applying it in the colour pass alone would
leave the depth prepass, the shadow programs and the ray-traced alpha test disagreeing with it. The
report is once per component for as long as its instances keep such an alpha, and it looks again
when the instance set is resized, replaced or invalidated (`InvalidateMergedCache`, the component's
contract for an edit in place). A material that brings its own shader is drawn with that shader; a
tinted batch on one is reported once per shader name (`Renderer3D::DrawMeshInstanced`), since the
engine cannot know whether it reads the lane.

Until #1691 the colour was authored, serialized, batched and uploaded, and no shader read it, so
`InstancingDemo.olo`'s 500 yellow-green cubes drew neutral grey. Above the GPU-cull threshold it was
lost one step earlier: `SubmitGPUCulledInstanced` built the records the cull compacts from the
transforms alone, which also dropped the picking ID, the free float and the lightmap region of any
batch of 1024 instances or more. A ray-traced hit reads the same tint from
`GPUSceneInstance::Tint` ([gpu-scene-record-contract.md](gpu-scene-record-contract.md) rule 18).
Pinned by `InstanceColourEvidenceTest.cpp` on Forward, Forward+ and Deferred, both submission
routes, and by `GpuPathTracerDevice.AnInstancesTintMultipliesTheAlbedoARayFindsOnItAndOnNoOtherInstance`.
The evidence test also requires `Renderer3D::GetStats().GPUCulledInstanceBatches` to be non-zero:
which route a batch takes depends on its size, the culling switches and the culler existing, and a
1156-instance field that was quietly CPU-culled would leave the compute-cull route untested.

---

## 6b. Never call `.length()` on a storage buffer

**Do not ask a storage buffer for its length; carry a count, or make a generation the bound.**
`.length()` compiles to `OpArrayLength`, and the Vulkan RHI maps most storage buffers through
`VK_DESCRIPTOR_MAPPING_SOURCE_INDIRECT_ADDRESS_EXT`, where a buffer's length is not knowable.
`vkCreateGraphicsPipelines` then **access-violates inside the driver** — it does not return an
error the RHI can report. Measured under a debugger on the dev box's NVIDIA driver (#1029):
`vvl::DispatchDevice::CreateGraphicsPipelines` -> `nvoglv64` -> `0xC0000005`, with the validation
layer's `VUID-VkPipelineShaderStageCreateInfo-pNext-11378` logged just before the fault:

```
vkCreateGraphicsPipelines(): pStages[1].pNext<VkShaderDescriptorSetAndBindingMappingInfoEXT>
  .pMappings[5].source (VK_DESCRIPTOR_MAPPING_SOURCE_INDIRECT_ADDRESS_EXT) ...
  %1180 = OpArrayLength %80 %356 0
=== CRASH: EXCEPTION_ACCESS_VIOLATION at 0x0 (write) ===
```

The trap is *where* it fails. The GLSL compiles, the SPIR-V validates, every OpenGL test passes,
and the shader-compilation tests stay green — the rejection happens at pipeline creation, on
Vulkan only, at run time. It cost a full live-editor round to find (#994).

What to do instead: pass the count in a UBO, or use an identity you already carry. GPU Scene's
material read validates the record's generation, which only comes from a link the registry
resolved this frame, so the index is inside the table by construction. Pinned for the GPU Scene
includes by `GPUSceneLayoutTest.NoGPUSceneIncludeAsksAStorageBufferForItsLength`, and for every
mesh / G-Buffer shader by `VulkanMeshPipelineFamily.EveryShippedMeshShaderProducesAPipeline`,
which scans the production SPIR-V for `OpArrayLength` before it can reach a driver (#1029).

Because the call crashes rather than failing, a test cannot provoke this construct and assert on
the result — it kills the process, and the SEH unwind skips the pipeline builder's `lock_guard`,
so the next `ReleaseAll()` deadlocks. Detect it in the SPIR-V; never hand it to the driver.

---

## 7. Include system

`#include` is resolved by the engine with cycle detection:

```glsl
#include "include/PBRCommon.glsl"
#include "include/FogCommon.glsl"
```

Available headers in `OloEditor/assets/shaders/include/`:
`CameraCommon.glsl`, `PBRCommon.glsl`, `WaterCommon.glsl`, `FogCommon.glsl`, `FogVolumeCommon.glsl`, `SnowCommon.glsl`, `PrecipitationCommon.glsl`, `WindSampling.glsl`, `LightProbeSampling.glsl`, `SphericalHarmonics.glsl`.

---

## 7a. Depth-prepass position invariance

The scene depth prepass binds minimal depth-only programs (`DepthPrepass*.glsl`)
in place of the four standard mesh programs (`PBR_MultiLight{,_Skinned}`,
`PBR_GBuffer{,_Skinned}`), then the color pass re-draws with
`glDepthFunc(GL_LEQUAL)` and depth writes off (see
`CommandDispatch::ResolveDepthPrepassShader`). Any rounding difference between
the two programs' `gl_Position` fails the depth test and punches pixel holes. So:

- The depth-prepass shaders replicate the standard programs' position math
  **expression-for-expression** (world position first, then view-projection;
  the same bone-accumulation loop for skinned).
- All of these vertex stages declare `invariant gl_Position;`.
- If you change position math in any standard mesh vertex stage, make the same
  change in the matching `DepthPrepass*.glsl` — and vice versa.
- A new mesh-drawing shader with different vertex math must NOT be added to the
  swap whitelist unless it gets its own matching depth-only variant; unswapped
  shaders safely run in full during the prepass.

MASK materials use `DepthPrepass_Mask{,Skinned}.glsl`, which must keep the exact
glTF alpha test from `PBR_MultiLight.glsl` (`baseColorFactor.a * albedo.a <
cutoff → discard`) so the prepass depth coverage matches the color pass.

### 7a-bis. `invariant` does not survive a change of COMPILE ROUTE

Everything above assumes both programs are built by the same compiler. Once the
heap-bindless route exists (§5a) that stops being automatic, and the failure is
not a binding failure at all — it is a *depth* failure.

`invariant gl_Position` constrains the optimizations of **one** compiler. It
cannot make two different front-ends round the same expression identically, and
the two routes are exactly that: shaderc → SPIR-V → SPIRV-Cross → driver for the
slot path, the driver's own GLSL front-end for the bindless one. Split the
contract group across the two and the color pass fails `GL_LEQUAL` against depth
its own prepass wrote.

**The trap is that a depth prepass has no samplers.** §5c is a rule about
declarations and binds, so it has nothing to say here, and `DepthPrepass.glsl`
would never mention `OLO_BINDLESS` on its own — it is precisely the file a
sampler-driven conversion sweep walks straight past. Converting the material
bucket moved `PBR_MultiLight` to the raw route and silently left the prepass
behind.

So: **every shader declaring `invariant gl_Position` must be on the same route,
all or none.** A shader with nothing to convert opts in explicitly:

```glsl
#define OLO_BINDLESS_ROUTE_PARITY 1

invariant gl_Position;
```

`OpenGLShader::WantsBindlessVariant` accepts that token alongside
`OLO_BINDLESS`; `BindlessShaderPipeline.DepthInvariantShadersAgreeOnTheCompileRoute`
fails if the group ever splits again.

**Do not expect this to look like a depth bug.** Measured on
`WorldOriginRebaseVisualEvidence`: 23340 dropout pixels on the sphere and **zero**
on the ground plane in the same frame. A curved surface's steep per-pixel depth
gradient turns a last-bit disagreement into a visible hole; a flat one absorbs it
entirely. It presents as "that mesh renders with blotchy holes", which is why it
survived a long hunt through shading, shadows, SSAO, TAA and post-processing —
all of which were excluded by measurement before the prepass was even suspected.
The tell, once looked at rather than averaged: the holes showed **sky**, not the
ground *behind* the sphere, so something had written depth there without colour.

## 8. Common mistakes

1. **Bare non-opaque uniform outside a block** → SPIR-V compile error. Wrap in a UBO block; only opaque types (samplers, images) may be standalone.
2. **Mismatched UBO binding** → silent data corruption. Cross-check `ShaderBindingLayout.h`.
3. **Missing MRT outputs** → broken entity picking or SSAO. Always write all three.
4. **`vec3` without padding** in UBOs → misaligned reads. Use `vec4` or add explicit padding.
5. **Binding-slot collision** → two resources fighting for the same slot. Check the tables above.
6. **Integer literal in float context** → SPIR-V error. Use `1.0` not `1`, `vec3(0.0)` not `vec3(0)`.
7. **Projecting `V` with a basis built from `V` itself is dead code — and so
   is measuring the projection *against* `V` again.** `GTAO.comp`'s per-slice
   horizon search (issue #533) had two layered instances of this:
   - `axisVS` was built as `cross(directionVS, viewNormal)`.
     `dot(viewNormal, cross(X, viewNormal)) == 0` is a pure vector-algebra
     identity for *any* `X` — crossing with the vector you're about to
     project is always perpendicular to it — so
     `projectedNormal = viewNormal - axisVS * dot(viewNormal, axisVS)`
     collapsed to `viewNormal` outright, and the derived tilt angle was
     exactly 0 for every slice on every pixel regardless of the surface's
     real orientation.
   - Fixing `axisVS` to use the camera's view vector instead (not the surface
     normal, not a value derived from it) stopped that collapse, but a
     *second*, quieter instance remained: `cosN` still divided
     `dot(projectedNormal, viewNormal)` by `|projectedNormal|`. For any
     orthogonal projection `P = V - axis·dot(V,axis)`, `dot(P, V) == |P|²` is
     also a plain linear-algebra identity — so that `cosN` always reduced
     back to `|projectedNormal|` again: non-degenerate this time (it varies
     per slice), but still not the intended "elevation relative to the slice
     plane's reference axis" quantity, so it silently washed out real
     occlusion the same way.
   Both are fixed by measuring consistently against the camera's per-pixel
   view vector (`viewVec = normalize(-pixCenterPos)`, not `viewNormal`, not a
   fixed screen axis) everywhere in the block: `orthoDirectionVS`, `axisVS`,
   and `cosN`'s dot target. General lesson: whenever a formula's basis,
   projection, *and* the dot product measuring the projection all reference
   the same vector `V`, stop and check which of those `dot(_, V)` terms are
   guaranteed by construction to reduce to something already known (0, or the
   projection's own length) — a bug at that point produces a plausible,
   non-obviously-wrong number, not a crash, and single-instance testing
   (checking only that the result is "nonzero" or "not exactly the old bug")
   can pass while a subtler version of the same mistake survives underneath.

---

## 8a. A large `const` array in a shared include is a LINK-time driver bomb, and glslc cannot see it

From issue #975's energy-compensation tables. A `const float kTable[256] = float[256](...)`
in `include/PBRClosureV2Energy.glsl`, dynamically indexed by a bilinear lookup:

- **glslc validated it clean** on both target envs — the front end is fine with it.
- **Single-call-site shaders compiled and RENDERED it fine** (the parity probe and the
  material-lab probe, on the same NVIDIA driver).
- `PBR_MultiLight{,_Skinned}.glsl` — which inline the lookup at THREE lighting call
  sites — **failed to LINK at runtime**: `error C5025: lvalue in assignment too complex`,
  eight times. SPIRV-Cross materialises a dynamically-indexed constant array as a
  function-local temporary copy, and enough inlined copies in a large fragment shader
  trip the driver's complexity limit.

And on this engine a runtime link failure is not loud: the scene renders **without that
material pass** — flat frames, missing geometry, "the halo never appeared" — which is why
it surfaced as 45 assorted visual-test failures rather than anything naming the shader.
The one place the actual error appears is the `OloEngine.log` line
`[OpenGL] Shader linking failed for '...'`; grep for it before chasing pixels.

Rules distilled:

- **Budget shader constant arrays by their EMITTED assignment count, not element count**,
  and assume every dynamically-indexed constant array is copied once per inlined call
  site. `POISSON_DISK_16` (16 vec2) is fine; 256 floats × 3 call sites is not.
- **Pack big tables**: two IEEE halfs per uint, four uints per uvec4 —
  `PBRClosureV2Energy.glsl` stores 544 scalars (272 nodes × two moments) in 68 `uvec4`
  constants, decoded with `unpackHalf2x16`, with the C++ twin decoding the same words
  so parity is exact. That is a quarter of the 272-element plain array that tripped
  C5025, verified linked in the big forward shaders on NVIDIA GL and on Vulkan (#1478).
  (A UBO or texture is the classic alternative; here the UBO namespace had one slot left
  and the free texture units collided with the shader's own Vulkan vertex-pull SSBO
  bindings — the ADR 0011 item-A2 single-set trap. Check both namespaces before assuming
  a resource slot is the easy way out.)
- **Declare a dynamically-indexed lookup table as a global, not `const`** (#1484). Even
  packed, the `const` table was re-materialised in private memory at every inlined lookup:
  radeonsi measured `PBR_MultiLight` at 48 KiB of scratch per pixel, its scratch buffer
  grew to 3.9 GiB with the deferred twin, and every submission after that was refused (a
  6 GiB card; the process spun, nothing crashed). As a global the same table costs 5 KiB.
  To measure a shader's scratch on the AMD box: `AMD_DEBUG=stats,ps` (or `cs`) with
  `MESA_SHADER_CACHE_DISABLE=true`; the `Shader Stats:` lines carry `Scratch:` and
  `PrivMem VGPRs:`. `AMD_DEBUG=vm` lists every driver buffer with its size.
- **Except on the raw bindless route, where the global form is what fails** (#1814). That
  route hands the text to the driver's own GLSL front end; no SPIRV-Cross re-materialises
  anything. On NVIDIA 621.14 the global table took the four largest lighting programs
  (`PBR_MultiLight`, `PBR_MultiLight_Skinned`, `DeferredLighting`,
  `DeferredIndirectSpecular`) off the route at link: `C5041: cannot locate suitable
  resource to bind variable "@TMP9741". Possibly large array`, at the line of
  `ggxEnergyEntry`'s `kGgxEnergyPacked[i >> 2][i & 3]`. Declared `const` there, all four
  link. `PBRClosureV2Energy.glsl` therefore declares both tables through
  `OLO_GGX_ENERGY_TABLE_STORAGE`, `const` under `OLO_RAW_BINDLESS_ROUTE` (a marker only the route's
  prologue defines; `OLO_BINDLESS` here would be the opt-in trap in the §5e table) and empty
  otherwise, and
  `ClosureV2.EnergyTablesGlslTwinCarriesTheSameNumbers` pins both arms. Smaller programs
  that include the same table linked either way, so again only the largest consumer shows it.
- **glslc validation and single-shader GPU tests do not cover the biggest consumer.**
  A shared-include change is only proven by compiling (or running) the largest shader
  that includes it — the full-suite visual tests are what caught this one.

## 8b. A data-dependent loop over indexed arrays is a COMPILE-time bomb on Mesa's AMD path

Write a per-subset step as `subset 0; if (subsets > 1) subset 1` with constant array indices,
never `for (int s = 0; s < subsets; ++s)` over `g_Fit[s]` / `g_Q[s * 2]` or an `inout` bound to
such an element. NVIDIA and llvmpipe compile the loop form in a second; Mesa's AMD compiler
(radeonsi on the CI box, RADV on the null device) took over 200 s and 14 GB on
`BC6HEncodeCommon.glsl` and was OOM-killed on every nightly for a week while every PR check
stayed green. Bisection, the dev-box reproduction on a RADV null device, and the two guards
(`ShaderCompileBudgetTest`, the test process memory ceiling):
[amd-mesa-shader-compile-blowup.md](amd-mesa-shader-compile-blowup.md).

## 9. Display-range vs HDR-linear post-process ordering

Some post-process kernels are written against the **[0,1] display range** and break
in unbounded HDR-linear space. The clearest example is **Contrast Adaptive
Sharpening** (`PostProcess_CAS.glsl`, `UpscalerRenderPass`): its contrast-headroom
term `min(mn, 2.0 - mx) / mx` and final `saturate()` both treat `1.0` as white. In
HDR-linear (pre-tonemap) the `2.0 - mx` term goes **negative** for any pixel brighter
than mid-grey, so amplitude clamps to 0 and *bright regions never sharpen* — the
effect silently disappears on exactly the highlights you most want crisp.

So CAS (and any sharpen / display-referred filter) runs **after `ToneMapPass`**, on
the LDR image (between `ToneMapPass` and `VignettePass` in the dynamic chain), not in
the HDR pre-tonemap band where MotionBlur/TAA/DOF live. When you insert a stage into
the post chain, every **downstream** consumer's `ReadFirstValidVersionedInputForPass`
candidate list must gain the new resource name *above* the stage it follows (CAS sits
above `ToneMapColor` in `VignettePass`/`FXAAPass`/`SelectionOutlinePass`/`UICompositePass`/`FinalPass`),
or the chain falls back past it and the stage's output is dropped. Placing CAS late
also means **fewer** candidate-list edits than the HDR band (5 consumers vs 11).

**The one sharpen that stays in HDR is TAA's own** (`PostProcess_TAA.glsl`, step 5), an
unsharp mask on the resolve. It is clamped to the current frame's 3x3 range (#1533): unbounded on
linear HDR, a pixel beside one bright sample has a 3x3 mean far above its own value, and the mask
drove it below zero, a black ring in the sample's bloom. The bound also clips raw-sample noise
excursions, which a linear mask scaled instead; a temporal-stability control arm that keeps the
sharpen is quieter for it.

**The sharpen stays out of the history.** The pass writes two attachments: the sharpened frame the
chain shows, and the resolve before the sharpen, which becomes `TAAHistory`
(`TAARenderPass::kHistoryAttachment`). Kept in the history, the mask's current-frame high-pass is
blended back in every frame and accumulates: on a stochastic coat that is sample noise, and the dog's
resolved coat held six times the converged estimate's high-frequency variance while its walk kept
half of what the samples alone shimmer (B6, #1533).
`VulkanPassSuite.TaaSharpenStaysInsideItsRangeAndOutOfTheHistory` reads the history sink back.

Future FSR1 EASU/RCAS *spatial upscale* (render below display res, then upscale) is
the opposite: EASU must run **early** (before display-res post), so when it lands it
splits — EASU pre-post, RCAS/CAS sharpen post-tonemap.

## 10. Porting D3D/HLSL reference code: audit every screen-space Y convention

XeGTAO's reference `NDCToViewMul/Add` constants negate the Y pair
(`-2/proj11`, `+1/proj11`) because **D3D texture v = 0 is the TOP row**. This
engine's compute passes consume GL-convention inputs — a compute shader's
`pixCoord` row 0 addresses the framebuffer **bottom** (the HZB is a 1:1
`texelFetch` copy of the scene depth; the view-normals texture is fetched
with the same coordinates) — so porting the D3D constants verbatim **negated
view-space Y for every position reconstructed from depth** while the decoded
surface normals stayed correct. Every horizon angle reflected about the
horizontal plane. The failure was invisible at the poses used to verify the
pass (looking straight down, the scene is symmetric about the view axis and
the reflection cancels) and catastrophic at grazing views: a full-frame
visibility collapse to the 0.03 floor over the sea/quay.

That collapse also *amplified* a co-located but *independent* defect — the
noise-weave "goosebumps" described in the next section. Fixing the Y
convention lifted the AO deck from 9.6 to 132.6/255 and dropped the weave
energy from 0.875 to 0.277, which read as "mostly fixed" and led to the weave
being written off as residual quantisation. It was not: it had its own root
cause and needed its own fix. **A large improvement in a metric is not
evidence that a co-located symptom shared the cause you just fixed** — when a
user reports the symptom is still there, believe them over the metric.

Rules distilled:

- When porting any screen-space reference (XeGTAO, FidelityFX, Unreal
  snippets): list every constant and formula that encodes an **NDC/UV/texel
  Y direction** (unprojection mul/add pairs, `SV_Position`-based math,
  gather offsets) and re-derive each for GL's bottom-left origin. Do not
  trust that "it renders plausibly" at one camera angle — verify at a
  **grazing** angle across a large flat surface, where a Y-reflection is
  maximally asymmetric.
- A reconstruction-convention bug and an integrator-math bug look identical
  in the output (dark/noisy AO). Separate them by *probing the inputs*: with
  `olo_render_probe_pixel`, a flat up-facing plane must decode to the same
  view-space normal the camera pitch predicts, and `LinearizeDepth` of the
  probed device-Z must match the known camera-to-surface distance. If the
  inputs check out and the math is pinned by CPU tests, the remaining
  suspects are the **uniform values** — read the upload site, not the shader.
- Pinned by `GTAOMath.NDCToViewConstantsUseGLConventionOnBothAxes`.

## 11. Quasi-random sampling: a locality-preserving index is not noise

XeGTAO seeds its per-pixel slice rotation and sample distances from a 64×64
**Hilbert-curve LUT**. It is easy to read that as "the LUT is the noise
texture" and use the stored value directly. It is not — a Hilbert curve is
**locality-preserving by construction** (that is the entire reason it is
used), so neighbouring pixels hold indices one apart. The LUT stores an
**ordering**; the **R2 low-discrepancy sequence** —
`frac(0.5 + index * vec2(0.75487766624669276005, 0.5698402909980532659114))`
— is what converts that ordering into a value, mapping sequential indices to
maximally-separated points in `[0,1)`.

Shipping `((idx + noiseIndex) & 0xFF) / 256.0` instead produced (issue #438
follow-up, reported as "goosebumps" on water):

| property (64×64 tile) | index-as-value | R2 |
|---|---|---|
| neighbour correlation, slice noise | **+0.83** | −0.10 |
| neighbour correlation, sample noise | **+0.83** | −0.26 |
| sample-noise range / mean | **[0, 0.62]** / 0.31 | [0, 1.0] / 0.50 |
| frame-to-frame correlation | **+0.977** | −0.45 |

Consequences, each of which is a recognisable on-screen signature:

- **A smooth noise field plus `round()` gives contours, not dither.** GTAO
  snaps each sample offset to whole pixels (`round(omega * offsetPixels)`).
  With decorrelated noise those boundaries fall independently per pixel and
  read as dither the denoiser and TAA remove. With a field that varies by
  ~1/256 between neighbours they fall along *level sets*, drawing a woven
  lattice that carries the LUT's **64px tile period** — measurable as an
  autocorrelation spike at lag 64 in the AO buffer.
- **It looked like a distance-banded artifact.** The lattice is only visible
  where the projected effect radius puts those contours at a resolvable
  spacing, so it occupied a band that *moved when the AO radius changed* —
  which reads as a radius/mip bug and sends you to the wrong code.
- **TAA could not fix it.** Advancing the index by 1 per frame slides the same
  field along the curve rather than redrawing it, leaving consecutive frames
  ~98% correlated. Temporal averaging needs a field that is *redrawn* each
  frame; that is what the reference's `index += 288 * (temporalIndex % 64)`
  stride is for. "Enabling TAA doesn't help" is therefore evidence *about the
  noise's temporal correlation*, not evidence that the artifact is
  geometric.
- **Deriving the second noise channel from the first is not independence.**
  `fract(noiseSlice * golden)` on an already-quantised `k/256` collapses to
  `fract(k * 0.00241)` — a ramp confined to `[0, 0.62)`, biasing every sample
  distance toward the pixel centre and undersampling the outer radius. Take
  both channels from the two R2 dimensions.

Rules distilled:

- Before using any LUT as noise, ask what it *stores*. An index, a curve
  parameter, or a sort key needs a decorrelating map; only a pre-baked blue
  noise texture is directly usable.
- Test noise **as a field, not as a formula**: nearest-neighbour correlation
  over one tile (want ≈ 0, negative is better), value range and mean, and
  frame-to-frame correlation. All three are cheap CPU assertions and each one
  maps to a distinct visible artifact.
- Pinned by `GTAOMath.R2NoiseDecorrelatesNeighbouringPixels`,
  `.SampleDistanceNoiseSpansTheFullUnitRange`,
  `.TemporalStrideRedrawsTheFieldEachFrame`, and
  `.GtaoShaderMapsHilbertIndexThroughR2Sequence`. Each threshold is paired
  with an assertion that the *regressed* formulation fails it, so the guards
  cannot pass vacuously.


## 12. A `texture()` sample after `discard` has no mip level

**Sample before the first `discard`, or take the UV's `dFdx`/`dFdy` before it and call
`textureGrad`.** `texture()` picks its mip level from the difference between the four UVs of a
2x2 quad. A `discard` ends some of those lanes, and a UV computed after it does not exist in them,
so the level is undefined. No vendor is safe: Mesa on Radeon read the smallest mip level at the edge
of a decal, where NVIDIA showed nothing, and NVIDIA drew wrong leaf pixels in the foliage.

The six decal shaders took `dFdx(worldPos)` before their box `discard` for this reason, but still
computed the decal's UV and sampled its map after it. On the Radeon every quad that straddled the
box's edge drew one pixel in the map's average colour: a thin line around the projection box, on
terrain the map leaves bare. The nightly reported it as 169 wrong pixels against a limit of 151
(`TerrainDataOverlayEvidence.ACroppedPictureDrawsTheWholeFieldsFrame`), which reads like filtering
noise. The pictures from the run's `gpu_amd_golden_diffs` artifact showed that all 169 pixels lay on
that line and that the strip itself matched. Look at the pictures before widening a limit.

The foliage cutout was sampled after the mesh-to-card dither's `discard`. On an RTX 4090 that moved
500 to 770 pixels of a 960x540 frame, single dots on the trees in the hand-over band. The control that
settled which picture is right: the old order with `textureGrad` and derivatives taken before the
`discard` came within 18 pixels of the new order, and stayed 500 or more away from the old one.

Pinned by `DecalReceiverFacing.EveryDecalShaderSamplesBeforeItsFirstDiscard` and
`FoliageDepthNormalPrepassShader.TheCutoutIsSampledBeforeTheFirstDiscard`.

A hand-written `dFdx` / `dFdy` breaks the same way. The leaves' tangent frame was built after the alpha
test, and their normal, roughness and thickness maps were sampled there. On OpenGL (RTX 4090) the
pixels at the edge of every cutout had no frame and the wrong mip level. A spruce bough close up
differed from Vulkan by more than 4/255 on 65,000 of 518,400 pixels, and on 178 once the derivatives
were taken first and handed to `textureGrad`. Moving only the frame made the whole tree no better: fix
both halves together. Vulkan showed the right picture all along (#2171). Pinned by
`TheLeafFrameTakesItsDerivativesBeforeTheFirstDiscard` in the same suite and the `Cutout` shape of
`FoliageLeafReliefEvidence`.

The masked PBR, water and fluid shaders still sample after a `discard`; whether any of them shows it
is open (#2198).

## 13. The cross product of two screen derivatives changes sign on Vulkan

**Take the side of a derived normal or tangent frame from the surface or the eye, never from the
order of `dFdx` and `dFdy`.** Vulkan's framebuffer y runs down, so `dFdy` has the opposite sign there
and `cross(dFdx(p), dFdy(p))` points away from the viewer. Nothing fails: the picture is lit wrongly.

Four shaders had it. What each takes the side from now:

| shader | what Vulkan showed | the side comes from |
|---|---|---|
| `PBRCommon.glsl`, `applyNormalMapTBN` | normal maps mirrored | the UV Jacobian |
| `Decal_GBuffer_Normal.glsl` | the surface under a decal faced away | the view ray |
| `FoliageSurface.glsl`, `oloFoliageTangentFrameFrom` (#2171) | leaf veins shaded as grooves | the shading normal for a mesh and for the far card that stands in for one, the eye for the card of a layer without a mesh |
| `PostProcess_ToneMap.glsl`, underwater caustics (#2171) | the seabed read as a ceiling and had no caustics | the camera |

The shading normal is not always an answer. A flat foliage card's normal is straight up, in the
card's own plane, so its dot product with the plane's normal is rounding noise and turns over as the
card sways. Ask the eye there.

`abs()`, a length, a ratio of two derivatives and a mip gradient are safe. A test that feeds both
signs of `dFdy` to the function catches the fault without a Vulkan device
(`FoliageLeafTransmissionTest`); a captured frame in the `--olo-rhi=vulkan` process catches it end to
end (`FoliageLeafReliefEvidence`, `UnderwaterCausticsVisualTest`).

### Per-stage SPIR-V optimization opt-out

Vulkan shaders may explicitly use `#pragma optimize(off)` (that canonical spelling)
to skip shaderc's offline performance optimization for the stage. Other shaders
retain performance optimization. The source scanner ignores commented directives,
and the directive participates in the source-based cache key. The device driver
still compiles the SPIR-V. Use this only with measured compiler evidence, such as
ReSTIR PT's deeply nested ray-query shift/inverse/MIS call graph; validate both
runtime performance and numerical behavior after opting out.
