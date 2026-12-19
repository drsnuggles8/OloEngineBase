# Fuzz Corpus

Seed inputs for each libFuzzer harness. Files are organised per-target:

```
corpus/
  animation_binary/
  mesh_binary/
  input_action_yaml/
  content_definitions/
  image_decoder/
  scene_yaml/
  assimp_mesh/
  spirv_cross/
  geotiff/
  user_settings_yaml/
```

## Seeding strategy

Each corpus directory is pre-populated with:

1. **Valid files** — a handful of real `.oanim` / `.omesh` / input-action
   YAML files produced by the editor, so the fuzzer starts with a known
   structure and can mutate meaningful fields.
2. **Known past crashers** — every bug that surfaces gets a minimised
   reproducer committed here so regressions are caught on the first run.
3. **Intentionally broken inputs** — truncated headers, zero-byte files,
   single-byte files, magic-only files — to accelerate coverage of early
   bailout paths.

Files are never deleted from the corpus without review: they represent
coverage that the harness should keep hitting forever.

## Adding a corpus file

```bash
echo -n "" > corpus/mesh_binary/empty
printf 'OMSH' > corpus/mesh_binary/magic-only
```

Give a binary seed a `.bin` or `.spv` extension. `.gitattributes` marks those binary, and
`* text=auto` would otherwise rewrite a seed that holds `0x0A` but no NUL byte to CRLF on a Windows
checkout, so the smoke run would replay a different input from the one that crashed.

The fuzzer reads the corpus automatically when invoked by the `-smoke`
CMake target, or directly:

```bash
./FuzzMeshBinary -max_total_time=60 corpus/mesh_binary/
```

## Notable seeds

### `spirv_cross/crash_invalid_opcode_8962.spv`

48-byte SPIR-V blob the libFuzzer mutator discovered against
[`magic_only.spv`](spirv_cross/magic_only.spv). The header is well-formed
(magic, version 1.0, generator/bound/schema all parse), but instruction
word 5 declares opcode `0x2302` (8962) — not a real SPIR-V opcode. Stock
`spirv-cross.exe` from the Vulkan SDK crashes with `STATUS_ACCESS_VIOLATION`
during `Parser::parse()` on this input; SPIRV-Tools' `spvValidateBinary`
rejects it cleanly with "Invalid opcode: 8962".

Upstream's position on parser robustness against malformed input:
[KhronosGroup/SPIRV-Cross#2635](https://github.com/KhronosGroup/SPIRV-Cross/issues/2635)
(closed WONTFIX, 2026-05-21) — "The parser is not intended to exhaustively
deal with any invalid SPIR-V input. … SPIRV-Cross is not a bad clone of
spirv-val." `FuzzSpirvCross` now pre-validates with `spvValidateBinary` to
match the contract, so this seed is dropped on entry; it stays in the
corpus as documentation of the originally-discovered crasher and to guard
against the validator regressing.

### `assimp_mesh/regression_1917_q3d_huge_alloc.bin` and `assimp_mesh/regression_1917_csm_hang.bin`

The first ClusterFuzzLite runs for #1917 found both in Assimp importers the engine never meant to
open. `quick3ds*0` followed by `0xAD` bytes made `Q3DImporter::InternReadFile` try to allocate
0x2d747474470 bytes (an ASan out-of-memory abort). `$filename#` kept `CSMImporter::InternReadFile`
looping past libFuzzer's 25-second timeout. A malformed `.glb` reaches either, because Assimp falls
back to probing every compiled-in importer by signature. Assimp is now built with only the engine's
importers ([assimp-importers.cmake](../../../../cmake/triplets/shared/assimp-importers.cmake)), so
both inputs are rejected on entry. They stay here so that adding an importer back is caught.

### `scene_yaml/regression_1917_null_map_path.bin`

The PR-mode UBSan run found this 2 126-byte mutated scene (crash-9fed300f…). Among its broken
`MaterialComponent` blocks is `ThicknessMapPath:` with no value. yaml-cpp's `as<std::string>()` reads
a null node as the text `null`, so the deserializer loaded a file named `null`, attached the unloaded
`OpenGLTexture2D`, and the texture's destructor then called `glDeleteTextures` in a process with no
GL context (SEGV at `OpenGLTexture.cpp:632`). Map paths now read only scalars, and no texture
destructor touches GL for a texture that never created a GL object.
`ComponentRoundTrip.MaterialMapPathsWithNullValuesLoadNoMap` pins the parsing half.

### `assimp_mesh/regression_1917_fbx_parser_leak.bin`

The first batch run with Assimp instrumented found that this 35-byte malformed FBX leaked 8 bytes
in `FBX::Element::Element`. The FBX parser builds `Scope` and `Element` in a `StackAllocator` and
destroys them by explicit destructor calls, so a parse error mid-tree skipped the children already
parsed. The fix is upstream assimp/assimp@589717add (#6851), carried as a patch in
[`cmake/overlay-ports/assimp`](../../../../cmake/overlay-ports/assimp/) until the vcpkg baseline ships
it. LeakSanitizer reports a leak without changing the runner's exit code, so check for the report.

### `assimp_mesh/regression_2075_fbx_prop_length_overflow.bin`

PR #2075's `PR fuzz (undefined)` run (50177817840) found this 623-byte malformed 64-bit FBX whose
first scope sets `prop_length = 0xffffffff00000000`. `ReadScope` in Assimp 6.0.6's
`FBXBinaryTokenizer.cpp:339` checked `(begin_cursor + prop_length) > end`, overflowing the pointer
address space before the comparison (`-fsanitize=pointer-overflow`). Fixed by checking
`prop_length > Offset(begin_cursor, end)` (and bounds-checking `ReadData` advances before adding to
`cursor`) in
[`fbx-binary-tokenizer-offset-overflow.patch`](../../../../cmake/overlay-ports/assimp/fbx-binary-tokenizer-offset-overflow.patch)
until upstream assimp fixes it.

### `spirv_cross/valid_vulkan10_{vert,frag,comp}.spv`

The only seeds that pass the harness's `spvValidateBinary` gate, so the only way the fuzzer reaches
SPIRV-Cross at all: every other seed is rejected before `CompilerGLSL` runs. Built with the Vulkan SDK
1.4.357.0 tools, matching the harness's `SPV_ENV_VULKAN_1_0`:

```bash
glslc --target-env=vulkan1.0 -Os -o valid_vulkan10_vert.spv seed.vert   # likewise frag, comp
spirv-val --target-env vulkan1.0 valid_vulkan10_vert.spv
```

They cover a uniform block, push constants, vertex inputs and outputs, a combined image sampler with
`discard`, a storage buffer with a runtime array, a storage image, shared memory and a barrier.

<details><summary>Sources</summary>

```glsl
// seed.vert
#version 450
layout(set = 0, binding = 0) uniform Camera { mat4 ViewProjection; vec4 Tint; } u_Camera;
layout(push_constant) uniform Push { mat4 Model; } u_Push;
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;
layout(location = 0) out vec2 v_TexCoord;
layout(location = 1) out vec4 v_Tint;
void main()
{
    v_TexCoord = a_TexCoord;
    v_Tint = u_Camera.Tint;
    gl_Position = u_Camera.ViewProjection * u_Push.Model * vec4(a_Position, 1.0);
}
```

```glsl
// seed.frag
#version 450
layout(set = 1, binding = 0) uniform sampler2D u_Albedo;
layout(location = 0) in vec2 v_TexCoord;
layout(location = 1) in vec4 v_Tint;
layout(location = 0) out vec4 o_Color;
void main()
{
    vec4 albedo = texture(u_Albedo, v_TexCoord) * v_Tint;
    if (albedo.a < 0.5)
        discard;
    o_Color = albedo;
}
```

```glsl
// seed.comp
#version 450
layout(local_size_x = 64) in;
layout(std430, set = 0, binding = 0) buffer Particles { vec4 Data[]; } b_Particles;
layout(set = 0, binding = 1, rgba8) uniform writeonly image2D u_Output;
shared float s_Sum[64];
void main()
{
    uint i = gl_GlobalInvocationID.x;
    s_Sum[gl_LocalInvocationID.x] = b_Particles.Data[i].w;
    barrier();
    b_Particles.Data[i].xyz += vec3(s_Sum[(gl_LocalInvocationID.x + 1u) % 64u]);
    imageStore(u_Output, ivec2(int(i), 0), vec4(b_Particles.Data[i]));
}
```

</details>
