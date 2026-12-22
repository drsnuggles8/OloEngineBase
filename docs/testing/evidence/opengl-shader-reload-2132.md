# OpenGL graphics shader reload (#2132)

Check a rejected edit by unbinding the program, binding it again and drawing through its
original uniform buffer. A program ID alone can survive even when `Bind()` stops working.

## Rejection and recovery

On 2026-12-21 the windowless Windows Debug tests ran on a GeForce RTX 4090, OpenGL 4.6
driver 621.47. Run each case below from the repository root with
`OloEngine-Tests --olo-require-gpu --gtest_filter=ShaderCompileFailureRecovery.<case>`.
Use an owned correctness grant on the owner PC.

| Case | GL links attempted for the edit | Old reload at `3f40f949a` | Fixed at `660f17631` |
| --- | ---: | --- | --- |
| `GraphicsCompileFailureKeepsTheLiveProgram` | 0 | Failed after the vertex syntax error | Passed |
| `GraphicsLinkFailureKeepsTheLiveProgram` | 1 | Failed after the driver rejected mismatched `v_Color` types | Passed |

Both controls lost readiness. Rebinding left program 0 current, the pixel stayed
transparent black and the pack writer skipped the shader. The link failure also
changed `Tint` from binding 13 to 14 and dropped the buffer.

Both fixed cases drew RGBA (0, 255, 0, 255) after rejection. They retained the original
program, RHI handle, revision, registry, buffer, both SPIR-V maps and packed source hash.
Repairing the file replaced the program, cleared the obsolete binding and advanced the
revision once. Both cases also passed together with `OLO_GL_SHADERS_FROM_GLSL=1` and
no match filter. The fixture cannot force asynchronous driver scheduling.

## Related coverage

The default OpenGL run passed 47/47, including bindless route changes, shader packs,
MCP result handling and the graphics and compute recovery cases. The native Vulkan
device run (`--olo-require-vulkan --gtest_filter=VulkanShaderPipeline.*`) passed 15/15,
including the pixel check after pipeline invalidation. The Vulkan scene run
(`--olo-rhi=vulkan --olo-require-vulkan`) passed 4/4. Both backends packed and loaded
six live Renderer2D shaders. No tests skipped. These runs used the test host only.

Use these GoogleTest filters with `--olo-require-gpu` for OpenGL and the scene flags
above for Vulkan.

```powershell
$scene = 'ShaderPackLiveLibrary.*:AllPaths/InstanceColourEvidence.AnInstancesColourTintsItsOwnInstanceOnBothSubmissionRoutes/*'
$gl = 'ShaderCompileFailureRecovery.*:OpenGLShaderRoute.*:OpenGLPipelineReadiness.*:ShaderResourceRegistrySelfRefTest.*:ShaderPackServedOnOpenGL.*:BindlessRawRoute.*:McpShaderReload.*:ShaderRegistryTest.*:' + $scene
```

`InstanceColourEvidence` writes each stem below with `.png` and `_Default.png` under
`OloEditor/assets/tests/visual/`. All six pairs showed two grey fields in the default
image and red/green and blue/yellow halves in the tinted image. These checks exercise
ordinary rendering independently of the 1×1 reload draw above.

| Capture stem | CPU-culled red half, mean green before → after | GPU-culled blue half, mean red before → after |
| --- | ---: | ---: |
| `InstanceColour_GL_Forward` | 130.20 → 59.89 | 128.98 → 54.84 |
| `InstanceColour_GL_ForwardPlus` | 130.20 → 59.89 | 128.98 → 54.84 |
| `InstanceColour_GL_Deferred` | 130.20 → 59.73 | 128.98 → 54.67 |
| `InstanceColour_Vulkan_Forward` | 130.19 → 59.90 | 128.98 → 54.84 |
| `InstanceColour_Vulkan_ForwardPlus` | 130.19 → 59.90 | 128.98 → 54.84 |
| `InstanceColour_Vulkan_Deferred` | 130.19 → 59.73 | 128.98 → 54.66 |
