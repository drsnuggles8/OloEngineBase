# GPU Scene motion for virtual parts and groom curves

On 2026-12-20, all eight supported paths produced motion on the frame the subject
moved and zero moving pixels on the next frame. The windowless Release tests ran
on an RTX 4090 at `34fd90a12` (#2116 and #2117 under #2062).

## What the temporal resolve sees

Each camera stays fixed for four warm-up frames, a translation of 0.25 world
units in X and a frame holding that position. The tests check the geometry kind,
resolved link, X deltas of 0.25 then 0, and zero unlinked draws. With native
TAA and one sample, every pixel in SceneColor attachment 3 must have finite
X and Y velocity. The tests count a pixel as moving when its absolute X
velocity exceeds 0.01. More than 500 must move on
the first frame and fewer than 50 on the second. Aliasing the previous
transform to the current one would lose the first signal.

| Subject | Backend | Path | Front moved | Side moved | Front held | Side held |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| VirtualPartMotion | GL | Deferred | 24509 | 25783 | 0 | 0 |
| VirtualPartMotion | Vulkan | Deferred | 24509 | 25783 | 0 | 0 |
| GroomCurveMotion | GL | Forward | 80801 | 90366 | 0 | 0 |
| GroomCurveMotion | Vulkan | Forward | 80802 | 90365 | 0 | 0 |
| GroomCurveMotion | GL | ForwardPlus | 80794 | 90214 | 0 | 0 |
| GroomCurveMotion | Vulkan | ForwardPlus | 80794 | 90214 | 0 | 0 |
| GroomCurveMotion | GL | Deferred | 80801 | 90366 | 0 | 0 |
| GroomCurveMotion | Vulkan | Deferred | 80802 | 90365 | 0 | 0 |

Both Forward paths exclude static and skinned virtual geometry on both backends.
[RendererSupport.h](../../../../OloEngine/src/OloEngine/Renderer/Support/RendererSupport.h)
returns `RequiresDeferred` for those four combinations.

The composite captures in `OloEditor/assets/tests/visual/` use
`<Subject>_<Backend>_<Path>_<Front|Side>_<Moved|Held>.png` with the table's
spelling. Inspection of all 32 showed the red sphere or the strand coat in both
views, with the same final pose in each pair. The counts come from the velocity
readback. The PNGs show visibility and framing.

## Additional controls

- The Vulkan coat test places the request 100 units off screen. The resolved
  curve link kept the coat visible and the occluder reduced its coverage.
  GPU deformation, delayed proxy reads and GPU versus CPU proxy builds also passed.
- In the OpenGL walking scene, Deferred TAA sampled `SceneVelocity`. Motion in
  22,718 of 921,600 texels (2.47%) differed from the opaque G-buffer. With
  motion blur and TAA, adding a second view before or after the main view
  changed zero main-view pixels in either order.
- OpenGL passed virtual skinning from three angles, ray tracing proxy registration
  and both per-sample and resolved 4× MSAA. The groom depth and wetness sweeps
  covered native, bilinear and FSR2 at 720p and 1080p on all three paths.
  Forward MSAA requests stayed at 1×. Vulkan reported FSR2 unsupported.
- The point-light coat shadow overlapped the atlas shadow by 0.981 on both
  backends at Deferred 4× MSAA. At Forward scale 0.67 the overlap was 0.984
  on GL and 0.993 on Vulkan. Disabling local shadow layers gave zero shadow
  pixels in all four controls. The `GroomSceneShadow_*_Forward_Scale67_*.png`
  captures show different borders outside the reduced viewport. These comparisons
  measure shadow overlap within each backend and cannot establish full-frame parity.

The green virtual sphere stayed in frame in all 12
`DynamicRenderScale_<Backend>_<Path>_Scale<percent>.png` captures.
The entries below count green pixels. On each backend, halving render scale
selected three clusters, matching the equivalent native threshold. The original
threshold at native scale selected five.

| Backend | Path | 100% | 75% | 50% |
| --- | --- | ---: | ---: | ---: |
| GL | Deferred | 3804 | 2138 | 925 |
| Vulkan | Deferred | 3805 | 2138 | 926 |
| GL | Deferred4x | 3759 | 2101 | 907 |
| Vulkan | Deferred4x | 3759 | 2102 | 910 |

## Reproduce

From the worktree root, run `build-cached\OloEngine\tests\Release\OloEngine-Tests.exe`
windowless under a correctness grant. Use the PowerShell filters below in order,
one process per row. All 23 cases passed with no skips. All three Vulkan runs
reported `EXERCISED`. The logs showed no shader failures or Vulkan validation errors.

| Arguments | Passed |
| --- | ---: |
| `"--gtest_filter=$motion"` | 2 |
| `"--gtest_filter=$motion" --olo-rhi=vulkan` | 2 |
| `"--gtest_filter=$passes" --olo-require-vulkan` | 4 |
| `"--gtest_filter=$extra"` | 6 |
| `"--gtest_filter=${scale}:$blur"` | 5 |
| `"--gtest_filter=$scale" --olo-rhi=vulkan` | 4 |

```powershell
$motion = 'GroomCurveMotionEvidence.*:VirtualPartMotionEvidence.*'
$blur = 'GroomSimulationVisualEvidenceTest.ASecondViewOfTheFrameLeavesTheCoatTheMainViewDraws'
$passes = @(
    'VulkanPassSuite.GroomStrandCoatCoversPixelsUnderTheVulkanClipConvention'
    'VulkanPassSuite.GroomGpuDeformedCoatIsTheCpuDeformedCoat'
    'VulkanPassSuite.GroomProxyVerticesSurviveADelayedRead'
    'VulkanPassSuite.GroomProxyBuiltOnTheGpuMatchesTheCpuBuild'
) -join ':'
$extra = @(
    'VirtualGeometryVisualEvidence.RendersUnderDeferredMSAA'
    'VirtualGeometryVisualEvidence.ASkinnedVirtualMeshDeformsOnScreenFromEveryAngle'
    'VirtualGeometryVisualEvidence.VirtualMeshReachesGPUSceneAsARayTracingProxy'
    'GroomAnimalsAcceptanceEvidenceTest.TheDeferredResolveSamplesTheWalkingCoatsOwnMotion'
    'GroomWetnessVisualEvidenceTest.WetnessAndClusterWalkSurviveMsaaUpscaleAndViewportChanges'
    'GroomSoftIntersectionVisualEvidenceTest.DepthInputsSurviveMsaaUpscaleAndViewportChanges'
) -join ':'
$scale = @(
    'AllPaths/DynamicRenderScaleEvidenceTest.EveryPathKeepsItsFramingAndLightingAtSubScale/Deferred'
    'AllPaths/DynamicRenderScaleEvidenceTest.EveryPathKeepsItsFramingAndLightingAtSubScale/Deferred4x'
    'PlainDeferred/DynamicRenderScaleClusterCutTest.*'
    'GroomSceneShadowVisualEvidenceTest.ALampsCoatShadowThroughTheVsmSurvivesMsaaAndARenderScale'
) -join ':'
```
