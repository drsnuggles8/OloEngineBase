enable_testing()

# Heavy-TU compile pool (issue #822): McpFieldRegistry.cpp is pulled OUT of the source list below
# and re-added via a FILE_SET after add_executable, but only when the pool is available — see the
# matching block in OloEngine/src/CMakeLists.txt for why the exclusion must stay conditional. This
# variable holds the one line so the huge inline source list below needs a single line touched,
# not restructured into a separate variable (a collision point for parallel branches on its own).
#
# MEMBERSHIP RULE (issue #1307): every TU measuring >= 1.5 GiB peak compiler RSS. Re-derive
# from the weekly `build-memory-debug-asan` artifact via scripts/analyze_proc_stat.py — see
# docs/agent-rules/build-memory-per-tu.md.
#
# Measured 2026-09-17, Linux clang 23.1.0, Debug + ASan, 1761 compiles at 99.9% coverage:
#
#     McpFieldRegistry.cpp              8.09 GiB   #1 of 1761, and the tree's heaviest TU
#     AutomationComponentRegistry.cpp   3.85 GiB   #2
#     ComponentRoundTripTest.cpp        1.63 GiB   #16
#     McpToolsRender.cpp                1.50 GiB   #17
#
# THE FIGURES THIS REPLACES WERE WRONG, not stale: the #822 follow-up's survey ran
# `cmake --build <dir> --target X -- '<obj>'`, which builds the WHOLE TARGET and then credited
# the largest of a dozen concurrent unrelated compiles to whichever TU was named. It reported
# ComponentRoundTripTest.cpp at 12,389 MB and RenderGraphTest.cpp at 8,619 MB; they measure
# 1.63 GiB and 0.94 GiB. RenderGraphTest.cpp is dropped from the pool accordingly (#1305).
#
# Compile TIME remains a poor proxy for memory and is how #822 originally missed these.
# oloctl's transport-free core (#1125), listed once in OloCtl/CoreSources.cmake and
# compiled by both the `oloctl` executable and this target. Included here rather
# than restated, so a new core source cannot reach one of the two and not the other.
include(${CMAKE_SOURCE_DIR}/OloCtl/CoreSources.cmake)

set(_olo_component_round_trip_src ComponentRoundTripTest.cpp)
if(OLO_HEAVY_COMPILE_POOL_AVAILABLE)
	set(_olo_component_round_trip_src "")
endif()

add_executable(OloEngine-Tests
		OloEngineTest.cpp
		# The suite's own `--olo-*` flags. Parsed in main() before gtest sees
		# argv; replaced twelve environment variables read from 26 sites.
		TestOptions.cpp
		# One report filename per test process. gtest picks its own when
		# GTEST_OUTPUT names a directory, with a check-then-create probe that
		# races under `ctest --parallel` and splices two suites into one file
		# (issue #1372). Rewritten in main() before InitGoogleTest resolves it.
		TestXmlOutputPath.cpp
		TestXmlOutputPathTest.cpp
		MemoryCeiling.cpp
		MemoryCeilingTest.cpp
		ProjectIsolation.cpp
		ProjectIsolationTest.cpp
		# --olo-crash-dump-dir: the crash reporter armed for a run, for a crash
		# gtest's per-test catch never sees (#2102).
		TestCrashDumps.cpp
		# A crash writes a dump and never opens a window, from before the first
		# static initialiser. cmake/GameModule.cmake and Fuzzing/ compile the
		# guard into every other test executable.
		CrashDialogGuard.cpp
		CrashDialogGuardTest.cpp
		# Per-process, per-case scratch paths. Every test that writes a file goes
		# through this instead of std::filesystem::temp_directory_path() — see
		# docs/agent-rules/shared-temp-dir-test-isolation.md (issue #789).
		TestTempDir.cpp
		TestTempDirTest.cpp
		# Large source assets staged per case as hard links to one copy per process.
		TestStagedFiles.cpp
		# The absolute paths of the asset root and the binaries tests launch; the one
		# file compiled with paths that name this worktree.
		TestPaths.cpp
		ScopedFileRestoreTest.cpp
		FastRandomTest.cpp
		RefTest.cpp
		Core/BuildInfoTest.cpp
		Core/GamePointerTest.cpp
		Core/KeyPressConsumeTest.cpp
		Core/UserSettingsTest.cpp
		Core/MonoDebuggerPolicyTest.cpp
		Core/TestProcessOutputTest.cpp
		# Guards the debug-lever registry, including the grep test that stops a
		# new lever from being added as a bare Env:: read again.
		Core/CVarTest.cpp
		Core/DebugLeversTest.cpp
		Core/LogFileNameTest.cpp
		Core/FrameTimeTailTest.cpp
		# Issue #1420: UUID() is called from several threads and must never repeat.
		Core/UUIDTest.cpp
		# Issue #1841: XXH64 and the canonical hasher a simulation state digest is built on.
		Core/CanonicalHasherTest.cpp
		Content/ContentDatabaseTest.cpp
		# Issue #1635: the one atomic write every serializer goes through.
		Core/AtomicFileWriteTest.cpp
		ContainerTest.cpp
		SnowSettingsTest.cpp
		SnowpackTest.cpp
		WindFieldTest.cpp
		SnowSurfaceTest.cpp
		WindSettingsTest.cpp
		PrecipitationSettingsTest.cpp
		PrecipitationEmitterTest.cpp
		PrecipitationViewTest.cpp
		PrecipitationSystemTest.cpp
		CoreUtilitiesTest.cpp
		MathTest.cpp
		CatenaryTest.cpp
		PortableMathTest.cpp
		# Issue #1019: every type compared whole-object through Math::BitwiseEqual
		# must have no padding bytes.
		BitwiseEqualLayoutTest.cpp
		ModelImporterTest.cpp
		MeshInterchangeTest.cpp
		# A real OpenUSD stage through the importer registry (#1575); empty without OLO_WITH_USD.
		UsdStageImportTest.cpp
		VolumeImportTest.cpp
		SceneMeshRaycastTest.cpp
		SlugFontRenderingTest.cpp
		AssetCreationTest.cpp
		AssetBinaryIntegrityTest.cpp
		AssetContentValidityTest.cpp
		AssetExtensionsCoverageTest.cpp
		AssetFileWatchPolicyTest.cpp
		SRGBTextureSupportTest.cpp
		AssetSceneLoadTest.cpp
		AssetGenerationTest.cpp
		AssetLuaScriptValidityTest.cpp
		AssetCSharpScriptValidityTest.cpp
		AssetPackTest.cpp
		RuntimeAssetPackTest.cpp
		AssetRegistryInvariantsTest.cpp
		AssetDependencyDirectionTest.cpp
		RuntimeAssetManagerTest.cpp
		# Issue #1365, cooked path: async-load cancellation under the real race and
		# estimate/actual/unknown byte accounting.
		RuntimeAssetLoadCancelTest.cpp
		# Shutdown() then the destructor must release the shared placeholder set once.
		AssetManagerShutdownTest.cpp
		AssetLoadedEventTest.cpp
		${_olo_component_round_trip_src}
		TilemapTest.cpp
		TilesetSerializerTest.cpp
		SkinDiffusionTest.cpp
		SkinProfileTest.cpp
		SkinTransmissionTest.cpp
		SkinLayeredSpecularTest.cpp
		SkinOralSurfaceTest.cpp
		SkinOcularSurfaceTest.cpp
		# Groom curve assets (#1232). The round-trip and determinism cases are the
		# issue's acceptance criteria; the Alembic-dependent halves self-guard on
		# OLO_WITH_ALEMBIC so the files compile with the option off.
		Groom/GroomRoundTripTest.cpp
		Groom/GroomCookDeterminismTest.cpp
		Groom/GroomRejectionTest.cpp
		Groom/GroomReferenceAssetsTest.cpp
		Groom/GroomPreviewTest.cpp
		# Strand visibility (#1246). The composition-mode seam is pure CPU, so the
		# machine that takes every capability fallback is also the machine that
		# tests it.
		Groom/GroomCompositionSelectionTest.cpp
		# A scene holding a stochastic groom requests its own temporal resolve
		# (#1429): the policy, the producer and the shipped scene it was filed against.
		Groom/GroomSceneTemporalResolveTest.cpp
		Groom/GroomRenderBudgetTest.cpp
		# Dense-coat self-shadowing (#1248). The pure selection seam: which
		# representation a coat gets and why it is not what was asked for.
		Groom/GroomCoatShadowSelectionTest.cpp
		# The strand cache's over-budget warning is said on change, not every frame (#1431).
		Groom/GroomCacheBudgetWarningTest.cpp
		# The strand cache holds its budget by demoting the farthest strand coats to cards (#1660).
		Groom/GroomCacheDemotionsTest.cpp
		# Coat groups, roles and coat variation (#1251). The role table's survival
		# through the cook, the per-role budget that keeps the silhouette, and the
		# pose-independence that makes a regional map stay attached.
		Groom/GroomCoatAuthoringTest.cpp
		# Coat authoring v4 (#1533): curl and wave measured on the emitted
		# stream (helix radius and pitch, planar wave, exact root), the v3 stream
		# bit for bit where nothing is authored, and the root-to-tip tint.
		Groom/GroomCoatCurlTest.cpp
		# Representation LOD (#1252). The strand/card/mesh ladder's selection and
		# its two anti-thrash mechanisms, the coverage compensation's linear rule,
		# and the card cook's determinism and density conservation.
		Groom/GroomLodContractTest.cpp
		# The cooked ambient depth (#1815): the code, the gate's CPU twin, the cook
		# and a card's members' mean.
		Groom/GroomAmbientDepthTest.cpp
		Groom/GroomStreamingTest.cpp
		# What a coat changing tier hands a worker, and the worker's coat bake (#1839, #1895).
		Groom/GroomPreparationDecisionTest.cpp
		Rendering/FoliageStreamingPayloadTest.cpp
		Groom/GroomRayTracingProxyTest.cpp
		# ...and the cooked format's half: the level survives the cook byte for
		# byte, the cook stays deterministic, a file from before the version bump
		# is refused by name, and a hostile level header is refused before it
		# sizes anything.
		Groom/GroomLodRoundTripTest.cpp
		Groom/GroomStrandMeshTest.cpp
		Groom/GroomBindingBuilderTest.cpp
		Groom/GroomBindingRoundTripTest.cpp
		Groom/ShippedGroomBindingTest.cpp
		Groom/GroomDeformationTest.cpp
		Groom/GroomGpuDeformationTest.cpp
		Groom/GroomRootFramesParityTest.cpp
		# The GPU guide expansion against the CPU's (#1589).
		Groom/GroomExpandGuidesParityTest.cpp
		# Guide simulation and body collision (#1250). The length/rest-shape
		# contract across frame rate, pause/resume and teleport; the fitted body
		# proxy; and the guide-to-strand interpolation that turns a few hundred
		# simulated guides into a moving coat.
		Groom/GroomGuideSimulationTest.cpp
		Groom/GroomGuideInfluenceTest.cpp
		Groom/GroomBodyColliderTest.cpp
		# Scene-shadow routing (#1323). The light-space one-texel width floor and
		# its authoring boundary: pure arithmetic, so the machine with no GPU is
		# the machine that pins the measurement the caster family rests on.
		Groom/GroomShadowWideningTest.cpp
		Groom/GroomCasterCoverageTest.cpp
		ComponentSerializerCoverageTest.cpp
		ComponentTupleCoverageTest.cpp
		ComponentHandlerCoverageTest.cpp
		OloHeaderToolOutputsTest.cpp
		OloHeaderToolClassifierTest.cpp
		OloHeaderToolModuleModeTest.cpp
		SceneSerializerFuzzRegressionTest.cpp
		SceneVersionTest.cpp
		EngineSubsystemSmokeTest.cpp
		AppLaunchSmokeTest.cpp
		GpuGateSwitchTest.cpp
		FunctionalTestFixtureCoverageTest.cpp
		PreCommitToolingSmokeTest.cpp
		PrefabOverrideTest.cpp
		ShadowMapTest.cpp
		PostProcessTest.cpp
		LightCullingTest.cpp
		SoundGraphBasicTest.cpp
		SoundGraphInstantiationTest.cpp
		SoundGraphTypedConnectionTest.cpp
		SoundGraphSampleAccurateTriggerTest.cpp
		SoundGraphVoiceSuspendTest.cpp
		SoundGraphParameterWiringTest.cpp
		SoundGraphControlRoutingTest.cpp
		SoundGraphCacheTest.cpp
		Physics2DTasksTest.cpp
		SoundGraphNodeSchemaCoverageTest.cpp
		AudioEventQueueTest.cpp
		AudioDSPTest.cpp
		AudioSpatializerTest.cpp
		AudioSoundGraphSpatializerTest.cpp
		VideoPlaybackTest.cpp
		Audio/CommandIDTest.cpp
		Audio/AudioCommandRegistryTest.cpp
		Audio/AudioEventsManagerTest.cpp
		Audio/AudioEventsSceneIntegrationTest.cpp
		Audio/VoiceManagerTest.cpp
		Audio/AudioSourceLifetimeTest.cpp
		Audio/AmbientSoundTest.cpp
		Audio/ReverbSpeakerLayoutTest.cpp
		SphericalHarmonicsTest.cpp

		Async/ParkingLotTest.cpp
		Async/MutexTest.cpp
		Async/MutexLockRateTest.cpp
		Async/SemaphoreTest.cpp
		Async/ManualResetEventTest.cpp
		Async/LockDebugTest.cpp
		Async/SharedMutexTest.cpp
		Async/SharedRecursiveMutexTest.cpp
		Async/ExternalMutexTest.cpp
		Tasks/TaskSystemTest.cpp
		HAL/ThreadManagerTest.cpp
		HAL/EventTest.cpp
		HAL/PlatformProcessPriorityTest.cpp
		Core/LogAttachedSinkTest.cpp
		# Issue #2162: what the map and set users need, and the workloads to compare containers on.
		Containers/AssociativeCallerContractsTest.cpp
		Containers/AssociativeWorkloadBenchmark.cpp
		Containers/ConcurrentQueuesTest.cpp
		Containers/HazardPointerTest.cpp
		Containers/LinkedListTest.cpp
		Containers/OwnedContainerInvariantsTest.cpp
		Containers/StringTest.cpp
		Memory/MemoryViewTest.cpp
		Memory/LockFreeAllocatorConcurrencyTest.cpp
		Memory/LockFreeFixedSizeAllocatorThreadExitTest.cpp
		Memory/LockFreeLinkThreadExitTest.cpp
		Templates/FunctionWithContextTest.cpp
		Templates/TypeTraitsTest.cpp

		# UI subsystem tests
		UI/UIInputFieldKeyboardTest.cpp

		# Rendering subsystem tests (Tiers 1-5)
		Rendering/DrawKeyTest.cpp
		Rendering/TransparentDepthOrderingTest.cpp
		Rendering/DeferredForwardOverlayRouteTest.cpp
		Rendering/TextureCompressionTest.cpp
		Rendering/BC6HBlockModeReader.h
		Rendering/BC6HQualityTest.cpp
		Rendering/BC6HModeCoverageTest.cpp
		Rendering/PropertyTests/BC6HGpuEncoderTest.cpp
		Rendering/TextureImportSettingsTest.cpp
		Rendering/MeshImportSettingsTest.cpp
		Rendering/TextureChannelAnalysisTest.cpp
		Rendering/BoundingVolumeTest.cpp
		Rendering/FrustumCullingTest.cpp
		Rendering/ObserverCameraTest.cpp
		Rendering/RendererSettingsBootstrapTest.cpp
		Rendering/ReflectionProbeSelectionTest.cpp
		Rendering/ReflectionProbeDistanceFieldTest.cpp
		Rendering/ProbeSceneCaptureRowsTest.cpp
		Rendering/PlanarReflectionMathTest.cpp
		Rendering/EditorCameraPoseTest.cpp
		Rendering/CameraPathTest.cpp
		Rendering/CameraRelativeTest.cpp
		Rendering/PictureFileTest.cpp
		Rendering/Renderer2DCameraRelativeTest.cpp
		Rendering/Renderer2DFlushOrderTest.cpp
		Rendering/TerrainCameraRelativeLODTest.cpp
		Rendering/TerrainGPUQuadtreeTest.cpp
		Rendering/TerrainGPUPickerLayoutTest.cpp
		Rendering/LODTest.cpp
		Rendering/FarFieldHLODTest.cpp
		Rendering/LODVisibleErrorTest.cpp
		Rendering/MeshOptimizationTest.cpp
		Rendering/SubmeshMaterialResolveTest.cpp
		Rendering/VirtualSkinnedBoundsTest.cpp
		Rendering/VirtualGeometryPageStoreTest.cpp
		Rendering/VirtualLightmapUVPackingTest.cpp
		Rendering/VirtualMeshBuilderTest.cpp
		Rendering/VirtualGeometryRenderScaleCutTest.cpp
		Rendering/VirtualMeshCookIdentityTest.cpp
		Rendering/VirtualMeshProxyTest.cpp
		Rendering/VirtualClusterCullParityTest.cpp
		Rendering/VirtualClusterTwoPhaseOcclusionTest.cpp
		Rendering/VirtualMeshletEligibilityTest.cpp
		Rendering/VirtualRasterCoverageTest.cpp
		Rendering/VirtualRasterDispatchArgsTest.cpp
		Rendering/MeshSourceBoundsTest.cpp
		Rendering/MeshBVHRaycastTest.cpp
		Rendering/PathTracing/ReferenceBRDFTest.cpp
		# #1255: independent references for the three specialised material
		# models, which the Cook-Torrance reference tracer above cannot
		# represent. Two files, split on the local / nonlocal line the issue's
		# second acceptance criterion draws.
		Rendering/PathTracing/FibreScatteringReferenceTest.cpp
		Rendering/PathTracing/LeafTransmissionReferenceTest.cpp
		Rendering/PathTracing/NonlocalTransportReferenceTest.cpp
		Rendering/PathTracing/ClosureV2Test.cpp
		Rendering/PathTracing/ClosureV2ConsistencyTest.cpp
		# #1347: oracles that share no code with the renderer. The headers in
		# Rendering/Oracles/ may include only the standard library, glm and
		# Core/Base.h; OracleIndependenceTest enforces that on the includes.
		Rendering/Oracles/OracleIndependenceTest.cpp
		Rendering/Oracles/BsdfIdentityOracleTest.cpp
		Rendering/Oracles/BsdfSamplingDistributionTest.cpp
		Rendering/Oracles/BsdfMutationDetectionTest.cpp
		Rendering/PathTracing/PathTracerFurnaceTest.cpp
		Rendering/PathTracing/PathTracerCornellBoxTest.cpp
		Rendering/PathTracing/ReferenceSceneBuilderTest.cpp
		Rendering/PathTracing/ReferenceEnvironmentTest.cpp
		# #1055: the GPU reference path tracer's headless half — the emissive
		# table against the reference emitter set, the accumulation-restart
		# rules, and the vertex layout the ray-query helpers hard-code.
		Rendering/PathTracing/GpuPathTracerContractTest.cpp
		# Shared by both ReSTIR contract tests: resolving the shader tree and
		# scanning a GLSL constant out of it. One copy, because two of them had
		# already drifted into resolving the path differently.
		Rendering/ReSTIR/ShaderSourceScan.h
		# #1140: ReSTIR DI's headless half — the shift Jacobian pinned by the
		# area/solid-angle measure identity, RIS unbiasedness, both bias modes'
		# normalisers, the corruption guards, and the GLSL constants scanned out of
		# the shader source.
		Rendering/ReSTIR/ReSTIRDIContractTest.cpp
		# #1140: does the assembled estimator compute the right number? Measured
		# against the ANALYTIC sum for a many-light set and against dense
		# quadrature for an area emitter, with a negative control that fails if
		# dropping the Jacobian does NOT bias the result.
		Rendering/ReSTIR/ReSTIRDIOracleTest.cpp
		# #1169: ReSTIR GI's headless half - the reconnection Jacobian pinned by
		# the same measure identity, its environment arm derived as a limit, the
		# age cap, the settings sanitizer, the technique table, the GLSL constants
		# scanned out of the shader source, and the DDGI hand-off asserted as an
		# exclusivity property over every combination of inputs.
		Rendering/ReSTIR/ReSTIRGIContractTest.cpp
		# #1169: does the assembled one-bounce estimator compute the right number?
		# Measured against dense stratified HEMISPHERE quadrature over an
		# analytically-shaded Lambertian occluder, with a negative control that
		# fails if dropping the Jacobian does NOT bias the result.
		Rendering/ReSTIR/ReSTIRGIOracleTest.cpp
		# #1211: suffix change-of-measure, invertible replay charts, and ownership contracts.
		Rendering/ReSTIR/PathShiftTest.cpp
		Rendering/ReSTIR/PathReplayChartsTest.cpp
		Rendering/ReSTIR/ReSTIRPTTechniqueTest.cpp
        Rendering/ReSTIR/ReSTIRPTDeviceTest.cpp
		Rendering/Baking/LightmapUnwrapTest.cpp
		Rendering/Baking/LightmapBakeParityTest.cpp
		Rendering/Baking/LightmapSkyAndTextureBakeTest.cpp
		Rendering/Baking/LightmapAtlasPagingTest.cpp
		Rendering/Baking/LightProbePathTracedBakeTest.cpp
		Asset/LightmapAssetSerializationTest.cpp
		Asset/RuntimeRepresentationStreamingPackTest.cpp
		Asset/TextureSourcePathResolutionTest.cpp
		Rendering/FoliageImpostorPlacementTest.cpp
		Rendering/FoliageLodTransitionContractTest.cpp
		Rendering/FoliageClearingEditTest.cpp
		Rendering/FoliageTileResidencyTest.cpp
		Rendering/FoliageTreeTableTest.cpp
		Rendering/FoliageCullStreamSizingContractTest.cpp
		Rendering/FoliageShadowInvalidationContractTest.cpp
		Rendering/FoliageAuthoredMeshContractTest.cpp
		Rendering/FoliageAlphaCoverageContractTest.cpp
		Rendering/AlphaCoverageMipsContractTest.cpp
		Rendering/CookedCutoutCoverageTest.cpp
		Rendering/VegetationAssetContractTest.cpp
        Rendering/FoliageWindContractTest.cpp
		Rendering/FoliageInteractionContractTest.cpp
		Rendering/FoliageImpostorShaderInterfaceTest.cpp
		Rendering/FoliageDepthNormalPrepassShaderTest.cpp
		Rendering/PODCommandTest.cpp
		Rendering/ShaderBindingLayoutTest.cpp
		Rendering/ShaderReflectionBindingTest.cpp
		Rendering/ShaderCrossConsistencyTest.cpp
		Rendering/ShaderUBOSizeConsistencyTest.cpp
		Rendering/ShaderStageInterfaceTest.cpp
		Rendering/ShaderStageContractTest.cpp
		Rendering/ShaderToolchainFloorTest.cpp
		Rendering/ShaderCompileBudgetTest.cpp
		Rendering/ShaderPackTest.cpp
		Rendering/ShaderPackContentHashTest.cpp
		Rendering/ShaderPackBakeTest.cpp
		Rendering/ShaderBinaryCacheRoundTripTest.cpp
		Rendering/ShaderResourceRegistrySelfRefTest.cpp
		Rendering/ShaderRegistryTeardownOrderTest.cpp
		Rendering/GLDebugMessageParseTest.cpp
		Rendering/FrameDataBufferTest.cpp
		Rendering/InstanceDataLayoutTest.cpp
		Rendering/PropertyTests/GPUSceneAnimatedRecordPropertyTests.cpp
		Rendering/PropertyTests/GPUScenePropertyTests.cpp
		Rendering/PropertyTests/GPUSceneLayoutTest.cpp
		Rendering/PropertyTests/GPUSceneGpuTest.cpp
		Rendering/PropertyTests/GPUSceneMaterialRecordPropertyTests.cpp
		Rendering/PropertyTests/GPUSceneLightRecordPropertyTests.cpp
		Rendering/PropertyTests/GPUSceneEnvironmentAndLifecyclePropertyTests.cpp
		Rendering/PropertyTests/GPUSceneLightAdapterTest.cpp
		Rendering/PropertyTests/GPUSceneRasterMigrationTest.cpp
		Rendering/PropertyTests/AnimatedGPUSceneEvidenceTest.cpp
		Rendering/PropertyTests/GPUSceneRasterMigrationEvidenceTest.cpp
		Rendering/PropertyTests/ModelComponentGPUSceneEvidenceTest.cpp
		Rendering/PropertyTests/GPUSceneAntiDuplicationRatchetTest.cpp
		Rendering/LightmapPageEncodingTest.cpp
		Rendering/GPUFrustumCullParityTest.cpp
		Rendering/GPUReadbackStatsLayoutTest.cpp
		Rendering/GPUPrefixSumTest.cpp
		Rendering/Splat/GaussianSplatPipelineTest.cpp
		Rendering/Splat/GaussianSplatVisualEvidenceTest.cpp
		Rendering/Splat/GaussianSplatLodTest.cpp
		Rendering/Splat/GaussianSplatGpuOrderingParityTest.cpp
		Rendering/PropertyTests/UniformBufferBindingOwnershipTest.cpp
		Rendering/PropertyTests/FrameBindingKnockoutTest.cpp
		Rendering/GPUPrefixSumPerfProbe.cpp
		Rendering/DDGI/DDGIRelocateBatchingPerfProbe.cpp
		Rendering/GPUHashMapTest.cpp
		Rendering/GPUPagedCacheTest.cpp
		Rendering/GPUCacheShaderResolveTest.cpp
		# #1345: what ready means on OpenGL (program link), counted step by step on a real context.
		Rendering/OpenGLPipelineReadinessTest.cpp
		Rendering/SkeletalDeformationContractTest.cpp
		Rendering/GPUParticleCompactionTest.cpp
		Rendering/GPUParticleWrapTest.cpp
		Rendering/ShaderDebugDrawContractTest.cpp
		Rendering/ShaderDebugDrawExpansionTest.cpp
		Rendering/GPUOcclusionCullParityTest.cpp
		Rendering/DeferredTwoPhaseOcclusionTest.cpp
		Rendering/ScatterBrushMathTest.cpp
		Rendering/SphereAreaLightMathTest.cpp
		Rendering/StarNestSkyMathTest.cpp
		Atmosphere/ClearAirTest.cpp
		Atmosphere/EphemerisMathTest.cpp
		Atmosphere/SkyKeyframeScheduleTest.cpp
		Atmosphere/SkyRepaintTest.cpp
		Atmosphere/ClimateTest.cpp
		Atmosphere/WeatherBlendTest.cpp
		Atmosphere/CloudDensityMathTest.cpp
		Atmosphere/AtmosphereSkyMathTest.cpp
		Rendering/PropertyTests/AtmosphereVisualEvidenceTest.cpp
		Rendering/PropertyTests/CloudGroundFadeEvidenceTest.cpp
		Rendering/PropertyTests/WeatherPauseTest.cpp
		Rendering/PropertyTests/SmallShadowEvidenceTest.cpp
		Rendering/PropertyTests/TimeOfDaySkyEvidenceTest.cpp
		Rendering/PropertyTests/ClearAirSkyEvidenceTest.cpp
		Rendering/PropertyTests/ComputedSkySceneTest.cpp
		Rendering/PropertyTests/ComputedSkyPerfProbe.cpp
		Rendering/PropertyTests/DriftWeatherVisualEvidenceTest.cpp
		Rendering/PropertyTests/VolumetricShadowVisualEvidenceTest.cpp
		Rendering/AutoExposureMathTest.cpp
		Rendering/ReflectionTierContractTest.cpp
		Rendering/LightingSignalContractTest.cpp
		Rendering/ScreenSpaceReflectionMathTest.cpp
		Rendering/ScreenSpaceDenoiseMathTest.cpp
		Rendering/ScreenSpaceGIMathTest.cpp
		Rendering/StochasticSamplerTest.cpp
		Rendering/SurfaceHistoryTest.cpp
		Rendering/TemporalReconstructionSequenceTest.cpp
		Rendering/TemporalHistoryRegistryTest.cpp
		Rendering/ContactShadowMathTest.cpp
		Rendering/OverdrawHeatmapMathTest.cpp
		Rendering/CASMathTest.cpp
		Rendering/EASUMathTest.cpp
		Rendering/RCASMathTest.cpp
		Rendering/FSR2PolicyTest.cpp
		Rendering/UpscaleSettingsSceneYAMLRoundTripTest.cpp
		Rendering/SSAOMathTest.cpp
		Rendering/GTAOMathTest.cpp
		Rendering/AmbientOccluderTest.cpp
		Rendering/SphereProxyAOMathTest.cpp
		Rendering/VRCSContractTest.cpp
		Rendering/VRCSClassifierGpuTest.cpp
		Rendering/ThreadGroupSwizzleTest.cpp
		Rendering/BloomMathTest.cpp
		Rendering/FogMathTest.cpp
		Rendering/ClusteredLightingMathTest.cpp
		Rendering/AtlasAllocatorTest.cpp
		Rendering/ShadowAtlasPackingTest.cpp
		Rendering/ShadowReceiverTexelRectTest.cpp
		Rendering/VolumetricFogMathTest.cpp
		Rendering/VolumetricShadowMapMathTest.cpp
		Rendering/MotionVectorMathTest.cpp
		Rendering/DDGI/DDGIMathTest.cpp
		Rendering/SSRHiZTraversalTest.cpp
		Rendering/RenderGraphFingerprintTest.cpp
		Rendering/RenderGraphFrameCaptureBackendTest.cpp
		Rendering/RenderGraphDeclarationIdentityTest.cpp
		Rendering/CommandPacketTest.cpp
		Rendering/CommandAllocatorTest.cpp
		Rendering/CommandBucketTest.cpp
		Rendering/RenderCommandHandleInitTest.cpp
		Rendering/CommandLifecycleCostTest.cpp
		Rendering/CommandLifecycleTest.cpp
		Rendering/CommandLifecycleCheck.cpp
		Rendering/CommandDispatchRecordingTest.cpp
		Rendering/UniformBlockContractSourceTest.cpp
		Rendering/UniformBlockContractTest.cpp
		Rendering/RenderGraphParallelRecordingTest.cpp
		Rendering/RenderGraphOutOfBandTest.cpp
		Rendering/RenderGraphOutOfBandScheduleTest.cpp
		Rendering/PODRenderStateChannelMaskTest.cpp
		Rendering/MirroredCullingTest.cpp
		#Rendering/CommandDispatchTest.cpp  # Requires full engine (calls CommandDispatch::Initialize which pulls in OpenGL statics)
		# Listed directly since #1305 dropped it from the heavy-compile pool (0.94 GiB, #34);
		# it no longer needs the variable indirection that held it out of this list.
		Rendering/RenderGraphTest.cpp
		Rendering/RenderGraphAttachmentViewExportTest.cpp
		# Phase 2 ratchet for the Vulkan-RHI epic (#691, ADR 0011): counts raw
		# glXxx() outside Platform/OpenGL/ and fails when it rises above
		# Rendering/rhi_boundary_baseline.json. Also the only TU that compiles the
		# declaration-only Renderer/RHI/ headers.
		Rendering/RHIBoundaryRatchetTest.cpp
		Rendering/RHIResourceRegistryTest.cpp
		Rendering/RHIDescriptorHeapTest.cpp
		Rendering/RHIEnumLoweringTest.cpp
		# #1300: the end-of-run "did this run actually exercise Vulkan?" banner
		# and --olo-require-vulkan. Every device-gated Vulkan test goes through
		# OLO_VULKAN_DEVICE_OR_SKIP (VulkanTestSupport.h), which reports here;
		# the banner prints below gtest's own summary so a skipped backend
		# cannot read as a tested one. Backend-independent: it compiles and
		# reports the "not selected" no-op when OLO_WITH_VULKAN=OFF.
		Rendering/VulkanCoverageReport.cpp
		Rendering/VulkanCoverageReportTest.cpp
		# #1358: the Vulkan capability report (--olo-vulkan-capability-report) and its
		# device-free formatter/classifier tests.
		Rendering/VulkanCapabilityReportTextTest.cpp
		Rendering/RendererSupportTest.cpp
		# #691 Phase 4: Vulkan device-selection gate (ADR 0010 capability contract).
		# SKIPs cleanly without a loader/device; compiles to a single SKIP when
		# OLO_WITH_VULKAN=OFF.
		Rendering/VulkanBringUpTest.cpp
		# #691 Phase 5: the pure Access -> (stage2, access2, layout) lowering
		# tables + the image-layout tracker. Headless (no device — fabricated
		# handles); compiles to a single SKIP when OLO_WITH_VULKAN=OFF.
		Rendering/VulkanBarrierLoweringTest.cpp
		Rendering/VulkanBufferHeapTest.cpp
		# #808: the async-compute queue — the queue-family selection policy
		# (including every reason a device has no async queue, which is what
		# CI hardware exercises) and the queue-family ownership-transfer
		# pair. Pure CPU; the device-gated round trip is in the same file
		# behind the usual SKIP ladder.
		Rendering/VulkanAsyncComputeTest.cpp
		# #806: parallel command recording — the layout-overlay merge rule
		# (pure CPU, fabricated handles) and the device-gated fork/join
		# (N items into N targets through one vkCmdExecuteCommands).
		Rendering/VulkanParallelRecordingTest.cpp
		# #691 Phase 5: the render graph's execution layer on a REAL device —
		# VMA transients, vkCmdPipelineBarrier2 batches, CommandBucket dispatch
		# through VulkanRendererAPI, asserted validation-error count == 0.
		# Same SKIP ladder as VulkanBringUpTest.
		Rendering/VulkanRenderGraphExecutionTest.cpp
		# #691 Phase 6: the shader path on a REAL device — VulkanShader
		# (vulkan_1_4 SPIR-V tier), descriptor-heap sampling, thin PSOs with
		# root-data binding mappings, vertex pulling, and the FXAA golden-pass
		# checkpoint (ADR 0011 §4/§5). Same SKIP ladder + zero-validation bar.
		Rendering/VulkanShaderPipelineTest.cpp
		# #1029: the mesh / G-Buffer shader family reaches a REAL VkPipeline. Every
		# other device-backed Vulkan suite builds from FullscreenBlit.glsl and test
		# shaders, so a construct the descriptor-heap binding model rejects (#994's
		# `.length()`) was invisible to all 7086 tests and only showed up in the
		# live editor. Derived family list + a probe pinning that the gate bites.
		# Same SKIP ladder + zero-validation bar.
		Rendering/VulkanMeshPipelineFamilyTest.cpp
		# #1345: PSO precaching without a device: the request ledger's miss
		# classification and counters, the PSO manifest round trip, and the
		# pipeline-key separation (incompatible configurations never share a key).
		Rendering/PipelineDeclarationContractTest.cpp
		# #1886: the packaged runtime's scene pipeline gate, with injected readiness.
		Rendering/ScenePipelineGateContractTest.cpp
		# #1906: the instanced GPU cull's routing with a kernel missing.
		Rendering/GPUCullRoutingContractTest.cpp
		Rendering/PipelinePrecacheContractTest.cpp
		# #691 Phase 7 Stage 1.2: the buffer/texture factory arms on a REAL
		# device — arena-versioned UBO addresses, texture upload/readback with
		# the mip blit chain and RGB->RGBA widening, the descriptor slot
		# cache's keying + recycling, SSBO data paths. Same SKIP ladder +
		# zero-validation bar.
		Rendering/VulkanResourceFactoryTest.cpp
		Rendering/VulkanDeviceLifetimeTest.cpp
		# The test main keeps implicit Vulkan layers (OBS capture, overlays) out
		# of the test process (#2122).
		Rendering/VulkanImplicitLayerIsolationTest.cpp
		# #691 Phase 7 Stage 1.6a: the facade draw path on a REAL device — an
		# unmodified GL-shaped pass body (FB bind, clear, shader bind, UBO
		# bind, BindTexture, DrawIndexed) renders through VulkanBindingState,
		# root-data assembly, the thin-PSO fetch and the lazy dynamic-
		# rendering scope. Same SKIP ladder + zero-validation bar.
		Rendering/VulkanDrawPathTest.cpp
		Rendering/VulkanRawBufferStorageBindingTest.cpp
		Rendering/VulkanBufferBindingDiagnosticsTest.cpp
		Rendering/VulkanRawBufferUploadTest.cpp
		# #1078: a texture hot-reload must refresh the image in place AND the
		# descriptor a consumer samples through. Draws sampling the texture and
		# reads the attachment back — a GetData() round-trip is the substituted
		# seam here and passes with the bug present.
		Rendering/VulkanTextureInPlaceReloadTest.cpp
		Rendering/VulkanCompressedTextureUploadTest.cpp
		# #691 Phase 7 Stage 1.6b: REAL passes through the REAL render graph on
		# a device — transients, planner barriers, pass bodies recording via
		# the process-global backend; first tenant is the golden-gated FXAA
		# pass. Same SKIP ladder + zero-validation bar.
		Rendering/VulkanPassSuiteTest.cpp
		# #978: the ray-tracing acceleration-structure scene manager. The
		# device-free half drives a REAL GPUScene (extraction and commit are
		# pure CPU) through a recording fake backend, so classification, the
		# refit heuristic, instance packing and the stale/reused-slot rule run
		# everywhere including CI. The device-backed half builds real BLAS/TLAS
		# structures and traces real rays; same SKIP ladder + zero-validation
		# bar as every other Vulkan tenant.
		Rendering/RayTracing/DeformedSurfaceCacheTest.cpp
		Rendering/RayTracing/RayHitNormalTransformTest.cpp
		Rendering/RayTracing/RayTracingDemandTest.cpp
		Rendering/RayTracing/RayTracingSceneTest.cpp
		# The device-free half of RayTracingProbe (#607): SubmitBatch's gate on
		# what ever reaches the GPU. Dispatch/Poll need a Vulkan device and are
		# covered live, but SubmitBatch needs nothing -- and it owns the BatchId 0
		# refusal that makes GetUnavailableBatchId()'s "no batch" sentinel sound.
		Rendering/RayTracing/RayTracingProbeSubmitTest.cpp
		Rendering/RayTracing/VegetationPolicyTest.cpp
		Rendering/RayTracing/RayTracingDeviceTest.cpp
		# #1055: the GPU reference path tracer against the CPU reference on a
		# real ray-tracing device — the same Cornell box for both, region means
		# within a stated budget, determinism and progressive accumulation
		# demonstrated on the device. Same SKIP ladder as the tenant above.
		Rendering/PathTracing/GpuPathTracerDeviceParityTest.cpp
		# #1056 hybrid ray-traced soft shadows. The technique SELECTION and its
		# fallback counters are backend-neutral and run everywhere; the rendered
		# mask is checked by the GPU visual-evidence tenant beside it, which skips
		# without a GL 4.6 context.
		Rendering/Shadow/ShadowTechniqueSelectionTest.cpp
		# The space a shadow ray is traced in. Its own tenant because the defect
		# it pins is a byte-identical no-op at the world origin, which is where
		# every rendered-frame check in this repo happens to sit.
		Rendering/Shadow/RayTracedShadowSpaceTest.cpp
		# #2091 the cached directional cascades: the stable matrices, the
		# static-caster bookkeeping and the per-frame decision (pure math), and
		# their rendered contract beside it.
		Rendering/Shadow/CascadeLayoutTest.cpp
		Rendering/Shadow/CascadeShadowCacheTest.cpp
		Rendering/PropertyTests/CachedShadowCascadeEvidenceTest.cpp
		Rendering/PropertyTests/RayTracedShadowVisualEvidenceTest.cpp
		Rendering/PropertyTests/ReSTIRDIVisualEvidenceTest.cpp
		Rendering/PropertyTests/ReSTIRGIVisualEvidenceTest.cpp
		Rendering/PropertyTests/ReSTIRLiveLightEvidenceTest.cpp
		# #1055: the GPU path tracer on a device that cannot trace — the path
		# every CI runner takes. Drives the real pipeline on the GL fixture and
		# demonstrates a byte-identical frame plus a named reason.
		Rendering/PropertyTests/GpuPathTracerFallbackTest.cpp
		Rendering/PropertyTests/GpuPathTracerFrameGraphTest.cpp
		# #691 Phase 4: the --rhi= / config-file backend-selection chain (headless).
		Rendering/BackendSelectionTest.cpp
		# Coordinate math of GPUResourceInspector::CaptureTexturePng's `region`
		# argument (#607 native-resolution capture): the top-left-origin rect must
		# land on exactly those texels through GL's bottom-up rows. Needs a GL
		# context (skips cleanly without) and a SYNTHETIC gradient — measured
		# against a live animated scene the mirrored position scored BETTER than
		# the correct one, so a live pixel-compare cannot pin this.
		Rendering/CaptureRegionReadbackTest.cpp
		# The mip-level count the GL inspector backend reports, and the memory
		# estimate derived from it. GL_TEXTURE_MAX_LEVEL is a sampling ceiling
		# defaulting to 1000, not a level count — reading it as one made every
		# texture report 1001 levels. Needs a GL context (skips cleanly without);
		# covers immutable (exact), partial-chain and mutable (probed) storage.
		Rendering/ResourceInspectorTextureQueryTest.cpp
		# #1608: CreateImmutable vertex/index buffers are GL immutable storage with
		# no flags (a mutable one keeps a resident system-memory copy), and the
		# inspector reads them. Needs a GL context (skips cleanly without).
		Rendering/ImmutableBufferStorageTest.cpp
		Rendering/ResourceHazardValidationTests.cpp
		Rendering/RenderGraphPathSwitchTests.cpp
		Rendering/FramePipelineTest.cpp
		Rendering/FrameCaptureTest.cpp
		Rendering/CommandBucketBenchmarkTest.cpp
		Rendering/RenderStateTest.cpp
		Rendering/OcclusionStateTest.cpp
		Rendering/OcclusionIntegrationTest.cpp
		Rendering/WaterGerstnerNormalScaleTest.cpp
		Rendering/WaterRenderingTest.cpp
		Rendering/FluidRenderMathTest.cpp
		Fluid/FluidKernelContractTest.cpp
		Fluid/CPUFluidSolverContractTest.cpp
		Rendering/PCSSShadowTest.cpp
		Rendering/VirtualShadowMapMarkPassTest.cpp
		Rendering/VirtualShadowMapVulkanShaderTest.cpp
		Rendering/VirtualShadowMapTest.cpp
		Rendering/VirtualShadowMapLocalTest.cpp
		Rendering/VirtualGeometryVirtualShadowTest.cpp
		Rendering/RenderingRegressionTest.cpp
		Rendering/SelectionOutlineTest.cpp
		Rendering/DeccerCubesLoadingTest.cpp
		Rendering/CrowdFarGeometryTest.cpp
		Rendering/CrowdShadowBoundsTest.cpp
		Rendering/AnimatedModelDedupTest.cpp
		Rendering/AnimatedModelImportSettingsTest.cpp
		Rendering/AssimpSmoothNormalsTest.cpp
		Rendering/AnimatedModelNormalsImportTest.cpp
		# Rendering property tests (require GL 4.5+ context; skip gracefully if unavailable)
		Rendering/PropertyTests/RenderPropertyTest.cpp
		Rendering/PropertyTests/FacadeReadbackParityTest.cpp
		Rendering/PropertyTests/CameraRelativeVisualEvidenceTest.cpp
		Rendering/PropertyTests/WorldOriginRebaseVisualEvidenceTest.cpp
		Rendering/PropertyTests/InstancedRebaseVisualEvidenceTest.cpp
		Rendering/PropertyTests/Renderer2DCameraRelativeVisualEvidenceTest.cpp
		Rendering/PropertyTests/PlanarReflectionVisualEvidenceTest.cpp
		Rendering/PropertyTests/HZBGeneratorResizeTest.cpp
		Rendering/HZBSourceExtentTest.cpp
		Rendering/PropertyTests/GPUOcclusionCullGPUTest.cpp
		Rendering/PropertyTests/ShaderDebugDrawGpuPushTest.cpp
		Rendering/PropertyTests/ShaderDebugDrawVisualTest.cpp
		Rendering/PropertyTests/FrameGraphDeclarationCacheEvidenceTest.cpp
		# Renderer state-machine harness (#1349): the trace language, the manifest,
		# the CPU policy tests, and the GL device pairs and negative controls.
		Rendering/StateMachine/StateMachineTrace.cpp
		Rendering/StateMachine/StateMachineCoverage.cpp
		Rendering/StateMachine/RendererStateMachineHarness.cpp
		Rendering/StateMachine/RendererStateMachinePolicyTest.cpp
		Rendering/StateMachine/RendererStateMachineComparisonTest.cpp
		Rendering/StateMachine/RendererStateMachineEvidenceTest.cpp
		Rendering/StateMachine/RendererStateMachineNegativeControlTest.cpp
		# Lifecycle soak (#1796): the CPU comparison and growth verdicts, the device soak.
		Rendering/Lifecycle/LifecycleSoak.cpp
		Rendering/Lifecycle/LifecycleSoakStatsTest.cpp
		Rendering/Lifecycle/LifecycleSoakTest.cpp
		Rendering/PropertyTests/GPUFluidSolverParityTest.cpp
		Rendering/PropertyTests/OcclusionCullVisualEvidenceTest.cpp
		Rendering/PropertyTests/AutoMeshLODVisualEvidenceTest.cpp
		Rendering/PropertyTests/OcclusionCullDeferredVisualEvidenceTest.cpp
		Rendering/PropertyTests/TemporalOcclusionEvidenceTest.cpp
		Rendering/PropertyTests/DeferredInstancedShadingEvidenceTest.cpp
		Rendering/PropertyTests/InstanceColourEvidenceTest.cpp
		Rendering/PropertyTests/InstancedCullSettingsTest.cpp
		Rendering/PropertyTests/TwoSidedMaterialEvidenceTest.cpp
		Rendering/PropertyTests/MaterialAnisotropyEvidenceTest.cpp
		Rendering/PropertyTests/MaterialSamplerContractTest.cpp
		Rendering/PropertyTests/MultiViewRenderingTest.cpp
		Rendering/PropertyTests/ScenePictureCaptureTest.cpp
		Rendering/PropertyTests/LightProbeRasterBakeTest.cpp
		Rendering/PropertyTests/ProbeBakeVisualEvidenceTest.cpp
		Rendering/PropertyTests/ShadowMapWithoutCastersTest.cpp
		Rendering/PropertyTests/ParentedLocalLightEvidenceTest.cpp
		Rendering/PropertyTests/OceanFFTGpuContractTest.cpp
		Rendering/PropertyTests/OceanCascadeTest.cpp
		Rendering/PropertyTests/OceanCascadeVisualEvidenceTest.cpp
		Rendering/PropertyTests/OceanFFTSpectrumTest.cpp
		Rendering/PropertyTests/PostProcessPropertyTests.cpp
		Rendering/PropertyTests/PbrPropertyTests.cpp
		Rendering/PathTracing/ReferenceBRDFGpuParityTest.cpp
		# Strand visibility (#1246). Pins the CPU coverage arithmetic against the
		# real compiled GroomStrandCommon.glsl: the measured comparison is computed
		# on the CPU, so a drift between the two makes every stochastic number a
		# description of a pattern that is not on screen.
		Rendering/PropertyTests/GroomStrandGpuParityTest.cpp
		# The cooked ambient depth's shader twin (#1815): unpack, gate and blend against
		# the compiled include/GroomAmbientDepth.glsl.
		Rendering/PropertyTests/GroomAmbientDepthParityTest.cpp
		Rendering/PropertyTests/GroomCoatTransmittanceParityTest.cpp
		Rendering/PropertyTests/GroomFibreGpuParityTest.cpp
		# #1450: the coat's environment term against a Lambertian surface under a
		# uniform sky, through every production irradiance-cube producer.
		Rendering/PropertyTests/GroomEnvironmentFurnaceTest.cpp
		Rendering/PropertyTests/GroomEnvironmentFurnaceEvidenceTest.cpp
		# #1255: the shipped shaders' linear AOVs against the independent
		# material references, and the keeper for the leaf lobe's C++
		# transcription.
		Rendering/PropertyTests/MaterialReferenceAovParityTest.cpp
		# #869: the readback edge of the richer bake world — the only part of it
		# that needs a device, and the one a headless run cannot cover.
		Rendering/PathTracing/ReferenceTextureCaptureGpuTest.cpp
		# #1445: a volume's client upload lands as the texels it describes --
		# RGBA16F's GL client type used to disagree with its own size check.
		Rendering/Texture3DUploadGpuTest.cpp
		Rendering/PathTracing/ClosureV2GpuParityTest.cpp
		# #1055: the two device-pinned twins the GPU path tracer draws through —
		# the v2 closure's SAMPLE and the Sobol'-Owen sampler.
		Rendering/PathTracing/ClosureV2SampleGpuParityTest.cpp
		Rendering/PathTracing/PathTracerSamplerParityTest.cpp
		# #1140: the reservoir ENCODING across a real RGBA32F target. The v1
		# packing produced denormals the GPU flushed to zero, which no headless
		# test could see because the arithmetic was right and the STORE lost it.
		Rendering/ReSTIR/ReSTIRDIReservoirGpuParityTest.cpp
		# #1169: the GI reservoir ENCODING across a real RGBA32F target. The same
		# lesson as DI's, one layout over: the arithmetic can be right on both
		# sides while the STORE loses the value, and no headless test can see it.
		Rendering/ReSTIR/ReSTIRGIReservoirGpuParityTest.cpp
		Rendering/PropertyTests/ShaderMathIdentityTests.cpp
		Rendering/PropertyTests/GLStateGuardTest.cpp
		Rendering/PropertyTests/RendererValidateTest.cpp
		Rendering/PropertyTests/ShaderUnitTests.cpp
		Rendering/PropertyTests/LightingSignalContractGpuTest.cpp
		Rendering/PropertyTests/PointLightEvaluatorParityGpuTest.cpp
		Rendering/PropertyTests/LightingSignalCompositionEvidenceTest.cpp
		Rendering/PropertyTests/ForwardScreenSpaceAOEvidenceTest.cpp
		Rendering/PropertyTests/SnowLayerEvidenceTest.cpp
		Rendering/PropertyTests/SnowSurfaceEvidenceTest.cpp
		Rendering/PropertyTests/DebugLinePathParityTest.cpp
		Rendering/PropertyTests/DeferredPointLightParityEvidenceTest.cpp
		# #1347: every declared {backend x path} arm renders the same scene rows and
		# compares the separated lighting terms across arms and against the
		# independent BSDF oracle. Arms come from RendererSupport::PathCoverageRows.
		Rendering/CrossPath/CrossPathLightingMatrixTest.cpp
		Rendering/PropertyTests/PerfRegressionTests.cpp
		Rendering/PropertyTests/DataRoundTripTests.cpp
		Rendering/PropertyTests/GoldenImageTests.cpp
		Rendering/PropertyTests/GoldenBaselineAuditTest.cpp
		Rendering/PropertyTests/SphereAreaLightVisualTest.cpp
		Rendering/PropertyTests/MaterialLabVisualEvidenceTest.cpp
		Rendering/PropertyTests/ClosureV2DeferredParityEvidenceTest.cpp
		Rendering/PropertyTests/SkinDiffusionEvidenceTest.cpp
		Rendering/PropertyTests/SkinMemoryEvidenceTest.cpp
		Rendering/PropertyTests/SkinProfileParityEvidenceTest.cpp
		Rendering/PropertyTests/SkinTransmissionEvidenceTest.cpp
		Rendering/PropertyTests/SkinLayeredSpecularEvidenceTest.cpp
		Rendering/PropertyTests/SkinTransmissionParityTest.cpp
		Rendering/PropertyTests/SkinLayeredSpecularParityTest.cpp
		Rendering/PropertyTests/SkinOralSurfaceParityTest.cpp
		Rendering/PropertyTests/SkinOralSurfaceEvidenceTest.cpp
		Rendering/PropertyTests/SkinOcularSurfaceParityTest.cpp
		Rendering/PropertyTests/SkinOcularSurfaceEvidenceTest.cpp
		Rendering/PropertyTests/SkinDigitalHumanEvidenceTest.cpp
		Rendering/PropertyTests/SkinReferenceHeadEvidenceTest.cpp
		Rendering/PropertyTests/SkinRiggedHeadEvidenceTest.cpp
		Rendering/PropertyTests/ForwardPlusInactiveBindingTest.cpp
		Rendering/PropertyTests/ProceduralSkyBakeTest.cpp
		Rendering/PropertyTests/ProceduralSkyVisualTest.cpp
		Rendering/PropertyTests/StarNestSkyBakeTest.cpp
		Rendering/PropertyTests/StarNestSkyVisualTest.cpp
		Rendering/PropertyTests/StarNestReflectionEvidenceTest.cpp
		Rendering/PropertyTests/TransmissionVisualEvidenceTest.cpp
		Rendering/PropertyTests/TransparentBlendOrderVisualEvidenceTest.cpp
		Rendering/PropertyTests/MorphDeformationVisualEvidenceTest.cpp
		Rendering/PropertyTests/WaterVisualEvidenceTest.cpp
		Rendering/PropertyTests/WaterSingleDisplacementEvidenceTest.cpp
		Rendering/PropertyTests/TilemapVisualEvidenceTest.cpp
		Rendering/PropertyTests/BenchmarkCaptureTest.cpp
		# The play-and-film check (issue #2161): the plan, camera and clearance reads
		# with their tests, and the two tool runs --olo-film starts.
		Rendering/Film/Film.cpp
		Rendering/Film/Film.h
		Rendering/Film/FilmPlanTest.cpp
		Rendering/Film/FilmTest.cpp
		Rendering/PropertyTests/ReferenceFixtureManifestTest.cpp
		Rendering/PropertyTests/MaterialLabSceneEvidenceTest.cpp
		Rendering/PropertyTests/ParallelRecordingSceneEvidenceTest.cpp
		Rendering/PropertyTests/PlayerCameraRigVisualEvidenceTest.cpp
		Rendering/PropertyTests/VirtualGeometryVisualEvidenceTest.cpp
		Rendering/PropertyTests/SubmeshMaterialPathParityTest.cpp
		Rendering/PropertyTests/NormalMapReliefTest.cpp
		Rendering/PropertyTests/MaterialOverridesVisualEvidenceTest.cpp
		Rendering/PropertyTests/ModelWarmCacheGeometryIdentityTest.cpp
		Rendering/PropertyTests/MeshAssetBoneInfluenceImportTest.cpp
		Rendering/PropertyTests/StaticMeshCoincidentCornerImportTest.cpp
		Rendering/PropertyTests/AnimatedModelCacheSurfaceTest.cpp
		Rendering/PropertyTests/GroomAnimalsCookedBindingTest.cpp
		Rendering/PropertyTests/VirtualGeometryRasterParityTest.cpp
		Rendering/PropertyTests/VirtualRasterSubSampleEvidenceTest.cpp
		Rendering/PropertyTests/VirtualMeshAssetPackTest.cpp
		Rendering/PropertyTests/VirtualMeshRealAssetCookTest.cpp
		Rendering/PropertyTests/ImportedMaterialPackTest.cpp
		Rendering/ImportedCorpus/ImportedCorpusFixtures.cpp
		Rendering/ImportedCorpus/ImportedCorpusImportTest.cpp
		Rendering/PropertyTests/FluidVisualEvidenceTest.cpp
		Rendering/PropertyTests/WaterStaleTexturePublicationTest.cpp
		Rendering/PropertyTests/CompressedTextureVisualEvidenceTest.cpp
		Rendering/PropertyTests/TextureAutoCookPackTest.cpp
		Rendering/PropertyTests/OceanFFTVisualEvidenceTest.cpp
		Rendering/PropertyTests/UnderwaterCausticsVisualTest.cpp
		Rendering/PropertyTests/SSRVisualEvidenceTest.cpp
		Rendering/PropertyTests/ReflectionTierTermEvidenceTest.cpp
		Rendering/PropertyTests/MeshVisibilityEvidenceTest.cpp
		Rendering/PropertyTests/VisualEvidenceGuards.cpp
		Rendering/PropertyTests/FineDetailDensityTest.cpp
		Rendering/PropertyTests/BloomVisualEvidenceTest.cpp
		Rendering/PropertyTests/ObserverCameraVisualEvidenceTest.cpp
		Rendering/PropertyTests/FogVisualEvidenceTest.cpp
		Rendering/PropertyTests/ClusteredLightingVisualEvidenceTest.cpp
		Rendering/PropertyTests/ShadowAtlasVisualEvidenceTest.cpp
		Rendering/PropertyTests/GroomPreviewVisualEvidenceTest.cpp
		Rendering/PropertyTests/GroomStrandVisualEvidenceTest.cpp
		Rendering/PropertyTests/GroomWorldReleaseTest.cpp
		Rendering/PropertyTests/GroomSoftIntersectionPropertyTests.cpp
		Rendering/PropertyTests/GroomSoftIntersectionPerfTest.cpp
		Rendering/PropertyTests/GroomSoftIntersectionShaderTest.cpp
		Rendering/PropertyTests/FramebufferIntegerSamplingTest.cpp
		Rendering/PropertyTests/GBufferDepthEntityResolveTest.cpp
		Rendering/PropertyTests/GroomSoftIntersectionWaterReplayTest.cpp
		Rendering/PropertyTests/GroomSoftIntersectionVisualEvidenceTest.cpp
		# A coat lit by its body's scene (#1618): fog, the probe volume's
		# ambient, the Forward+ cluster lists and their cost.
		Rendering/PropertyTests/GroomSceneLightingEvidenceTest.cpp
		Rendering/PropertyTests/GroomAmbientShaderTest.cpp
		Groom/GroomSoftIntersectionSerializationTest.cpp
		# Waterline-driven wet coats (#1615): the wetting curve, the response,
		# the wet strand's lie and the component in every format.
		Groom/GroomWetnessTest.cpp
		Rendering/PropertyTests/GroomWetnessShaderTest.cpp
		Rendering/PropertyTests/GroomWetnessVisualEvidenceTest.cpp
		Rendering/PropertyTests/GroomFibreVisualEvidenceTest.cpp
		# Dense-coat self-shadowing (#1248). The GL x {Forward, Forward+,
		# Deferred} cells plus the MSAA and non-native-resolution ones, and the
		# rebuild counters that answer criterion 4 as a number rather than a look.
		Rendering/PropertyTests/GroomCoatShadowVisualEvidenceTest.cpp
		# Scene-shadow routing, both directions (#1323). The GL x {Forward,
		# Forward+, Deferred} cells, with the coat's own footprint DERIVED by
		# toggling the strands rather than typed as a rectangle -- so "the coat's
		# shadow landed on the ground" and "the ground's shadow landed on the
		# coat" are measurements of two disjoint regions instead of the
		# background.
		Rendering/PropertyTests/GroomSceneShadowVisualEvidenceTest.cpp
		# After the groom suite: ShadowAtlasVisualEvidenceTest up to it is one unbroken run of the
		# Vulkan scene suites (`together` in vulkan_scene_weights.json).
		Rendering/PropertyTests/MaterialHeapLanesTest.cpp
		Rendering/PropertyTests/GroomBindingVisualEvidenceTest.cpp
		Rendering/PropertyTests/GroomSimulationVisualEvidenceTest.cpp
		Rendering/PropertyTests/GroomAnimalsAcceptanceEvidenceTest.cpp
		# The herd's coats (#1259): short and long fox coats grown on the Fox's
		# bind-pose surface, bound and parented, ridden through the walk, judged
		# for skin showing at the hero framings and across the LOD ladder.
		Rendering/PropertyTests/FoxCoatEvidenceTest.cpp
		# The furred dog showcase (#1533): the coat grown region by region on
		# the generated body, bound, lit and judged from every hero angle.
		Rendering/PropertyTests/DogShowcaseEvidenceTest.cpp
		Rendering/PropertyTests/DogPlayEvidenceTest.cpp
		Rendering/PropertyTests/DogAssetDeliveryTest.cpp
		Rendering/PropertyTests/DriftBoatDeliveryTest.cpp
		Rendering/PropertyTests/DriftKeeperDeliveryTest.cpp
		Rendering/PropertyTests/DriftKeeperEvidenceTest.cpp
		Rendering/PropertyTests/DriftHarbourCraneDeliveryTest.cpp
		Rendering/PropertyTests/KestrelArtCaptureEvidenceTest.cpp
		Rendering/PropertyTests/KestrelArtCostExperimentTest.cpp
		Rendering/PropertyTests/KestrelArtPackDeliveryTest.cpp
		# Criterion 4's pictures: both reference animals under front/side/backlight,
		# on all three rendering paths, plus the silhouette-under-budget and
		# layer-separability measurements a screenshot cannot make (#1251).
		Rendering/PropertyTests/FurCoatAuthoringVisualEvidenceTest.cpp
		Rendering/PropertyTests/VolumetricFogVisualEvidenceTest.cpp
		Rendering/PropertyTests/VolumeVDBVisualEvidenceTest.cpp
		Rendering/PropertyTests/ReflectionProbeVisualEvidenceTest.cpp
		Rendering/PropertyTests/ReflectionProbeParallaxVisualEvidenceTest.cpp
		Rendering/PropertyTests/SSGIDenoiserVisualEvidenceTest.cpp
		Rendering/PropertyTests/SSGIVisualEvidenceTest.cpp
		Rendering/PropertyTests/ScreenSpaceTemporalResolveEvidenceTest.cpp
		Rendering/DDGI/DDGIVisualEvidenceTest.cpp
		Rendering/PathTracing/DDGIReferenceParityTest.cpp
		Rendering/PropertyTests/OverdrawVisualEvidenceTest.cpp
		Rendering/PropertyTests/ContactShadowVisualEvidenceTest.cpp
		Rendering/PropertyTests/VirtualShadowMapVisualEvidenceTest.cpp
		Rendering/PropertyTests/ShadowFamilyVisualEvidenceTest.cpp
		Rendering/PropertyTests/VirtualShadowMapLocalVisualEvidenceTest.cpp
		Rendering/PropertyTests/CASVisualEvidenceTest.cpp
		Rendering/PropertyTests/EASUVisualEvidenceTest.cpp
		Rendering/PropertyTests/FSR2VisualEvidenceTest.cpp
		# Upscale keeps the native framing, and a groom coat stays on its body
		# under it (#1397, #1430).
		Rendering/PropertyTests/UpscaleFramingEvidenceTest.cpp
		# The dynamic render scale keeps framing and light clusters on every path (#1537).
		Rendering/PropertyTests/DynamicRenderScaleEvidenceTest.cpp
		# The split lighting taps partition the lit colour on every path (#1526).
		Rendering/PropertyTests/LightingTapEvidenceTest.cpp
		Rendering/PropertyTests/SSAOVisualEvidenceTest.cpp
		Rendering/PropertyTests/GTAOVisualEvidenceTest.cpp
		Rendering/PropertyTests/SphereProxyAOVisualEvidenceTest.cpp
		Rendering/PropertyTests/VRCSVisualEvidenceTest.cpp
		Rendering/PropertyTests/VRCSPerfProbe.cpp
		Rendering/PropertyTests/PCSSVisualEvidenceTest.cpp
		Rendering/PropertyTests/ShadowEarlyOutVisualEvidenceTest.cpp
		# #1533: the directional cascades are the FIRST directional light's; a
		# second sun must not be shadowed by them, on every path.
		Rendering/PropertyTests/SecondSunShadowVisualEvidenceTest.cpp
		Rendering/PropertyTests/TwoSidedShadowCastTest.cpp
		Rendering/PropertyTests/WaterShoreVisualEvidenceTest.cpp
		Rendering/PropertyTests/WaterShoreWaveTest.cpp
		Rendering/PropertyTests/WaterGeometryLodProfileTest.cpp
		Rendering/PropertyTests/WaterProjectedGridVisualEvidenceTest.cpp
		Rendering/PropertyTests/WaterSurfaceSamplerTest.cpp
		Rendering/PropertyTests/WaterDisturbanceFieldTest.cpp
		Rendering/PropertyTests/WaterDisturbanceRebaseTest.cpp
		Rendering/PropertyTests/WaterRainRippleTest.cpp
		Rendering/PropertyTests/WaterFoamAdvectionTest.cpp
		Rendering/PropertyTests/WaterSprayTest.cpp
		Rendering/PropertyTests/WaterFoamSprayRainVisualEvidenceTest.cpp
		Rendering/PropertyTests/WaterWakeShapeTest.cpp
		Rendering/PropertyTests/WaterWakeParityTest.cpp
		Rendering/PropertyTests/WaterWakeShapeVisualEvidenceTest.cpp
		Rendering/PropertyTests/WaterWakeVisualEvidenceTest.cpp
		Rendering/PropertyTests/WaterBuoyancyVisualEvidenceTest.cpp
		Rendering/PropertyTests/ShadowTerrainPropertyTests.cpp
		Rendering/PropertyTests/TerrainGenerationEvidenceTest.cpp
		Rendering/PropertyTests/TerrainHeightSampleConventionTest.cpp
		Rendering/PropertyTests/TerrainLayerTextureEvidenceTest.cpp
		Rendering/PropertyTests/TerrainShadowCasterEvidenceTest.cpp
		Rendering/PropertyTests/VoxelLayerTilingEvidenceTest.cpp
		Rendering/PropertyTests/TerrainCameraRelativeVisualEvidenceTest.cpp
		Rendering/PropertyTests/TerrainGPUQuadtreeVisualEvidenceTest.cpp
		Rendering/PropertyTests/DriftIslandFieldEvidenceTest.cpp
		Rendering/PropertyTests/TerrainGPUPickEvidenceTest.cpp
		Rendering/PropertyTests/TerrainVTCompressBC7Test.cpp
		Rendering/PropertyTests/TerrainGPUBrushParityTest.cpp
		Rendering/PropertyTests/TerrainGPUBrushVisualEvidenceTest.cpp
		Rendering/PropertyTests/TerrainVirtualTextureVisualEvidenceTest.cpp
		Rendering/PropertyTests/FoliageAuthoredMeshEvidenceTest.cpp
		Rendering/PropertyTests/FoliageAlphaCoverageWarningTest.cpp
		Rendering/PropertyTests/FoliageLodCoverageEvidenceTest.cpp
		Rendering/PropertyTests/CookedCutoutCoverageEvidenceTest.cpp
		Rendering/PropertyTests/FloraTraversalEvidenceTest.cpp
		Rendering/PropertyTests/FloraLooseCookedParityEvidenceTest.cpp
		Rendering/PropertyTests/FoliageCostBaselineTest.cpp
		Rendering/PropertyTests/FoliageVsmCardCutoverEvidenceTest.cpp
        Rendering/PropertyTests/FoliageGPUCullEvidenceTest.cpp
        Rendering/PropertyTests/FoliageStableCompactionTest.cpp
        Rendering/PropertyTests/FoliageTreeTableShaderTest.cpp
        Rendering/PropertyTests/ShadowAtlasFoliageCullEvidenceTest.cpp
        Rendering/PropertyTests/FoliageVsmCacheVisualEvidenceTest.cpp
        Rendering/PropertyTests/FoliageWindEvidenceTest.cpp
		Rendering/PropertyTests/FoliageLeafMaterialTest.cpp
		Rendering/PropertyTests/FoliageLeafTransmissionTest.cpp
        Rendering/PropertyTests/FoliageWindShaderTest.cpp
        Rendering/PropertyTests/WindFrameOrderTest.cpp
		Rendering/PropertyTests/FoliageInteractionShaderTest.cpp
		Rendering/PropertyTests/FoliageInteractionEvidenceTest.cpp
		Rendering/PropertyTests/FoliageLeafTransmissionEvidenceTest.cpp
		Rendering/PropertyTests/FoliageLeafReliefEvidenceTest.cpp
		Rendering/PropertyTests/FoliageGenerationEvidenceTest.cpp
		Rendering/PropertyTests/FoliageInstanceIdentityPropertyTests.cpp
		Rendering/PropertyTests/FoliageInstanceIdentityEvidenceTest.cpp
		Rendering/PropertyTests/FoliageHabitatClumpingPropertyTests.cpp
		Rendering/PropertyTests/FoliageHabitatEvidenceTest.cpp
		Rendering/PropertyTests/VoxelGreedyMeshVisualEvidenceTest.cpp
		Rendering/PropertyTests/VoxelMarchingCubesVisualEvidenceTest.cpp
		Rendering/PropertyTests/DeferredPropertyTests.cpp
		Rendering/PropertyTests/DeferredOverlayPassTests.cpp
		# Issue #865: the G-Buffer's sixth target (baked lightmap irradiance +
		# coverage) has three contracts a compiler cannot check — every G-Buffer
		# writer must write it, its sampler slot mirrors ShaderBindingLayout, and
		# the two paths' top ambient rung must stay the same rung. Headless text
		# scans in front of the GPU parity test.
		Rendering/PropertyTests/GBufferBakedGIContractTest.cpp
		Rendering/PropertyTests/CoverageChannelEvidenceTest.cpp
		# #1256 criteria 3 and 4: the three temporal defects measured over real
		# SEQUENCES of the real subjects (skin, hair, moving foliage) through the
		# real render graph, plus the render-path / upscale / MSAA / resolution
		# matrix. A settled capture cannot see any of these, which is what the
		# issue means by "static accumulated captures are insufficient".
		Rendering/PropertyTests/TemporalSubjectSequenceEvidenceTest.cpp
		# #1348: long-running temporal feedback as paired replays from one
		# sampling context: secondary-light and secondary-occluder perturb and
		# restore, run-level bias / drift / variance / response, and the reset
		# policy with its stale-history negative control.
		Rendering/PropertyTests/TemporalLongSequenceEvidenceTest.cpp
		Rendering/PropertyTests/GBufferCoverageChannelContractTest.cpp
		Rendering/PropertyTests/GBufferFlagsResolveEvidenceTest.cpp
		Rendering/PropertyTests/OITPropertyTests.cpp
		# Strand visibility (#1246). This file IS the criterion-1 comparison:
		# four composition modes against a 16x16-supersampled analytic reference,
		# on the CPU so the measured evidence is re-run by CI rather than quoted
		# from a PR body.
		Rendering/PropertyTests/GroomCoveragePropertyTests.cpp
		# Representation LOD (#1252). This file IS the criterion-1 comparison and
		# the issue's confidence-0.5 spike: thinning with and without the width
		# compensation, cooked cards, and the saturation measurement that decides
		# whether a shell tier is honest on any of the reference coats.
		Rendering/PropertyTests/GroomLodComparisonTest.cpp
		Rendering/PropertyTests/GroomShellSpikeBakeTest.cpp
		Rendering/PropertyTests/GroomShellSpikeEvidenceTest.cpp
		Rendering/PropertyTests/GroomShellSpikeIntersectionTest.cpp
		# ...and the same claims on real pixels: the hand-over's density on every
		# rendering path, the compensation's A/B, and the two hysteresis bounds
		# driven as CAMERA MOTION, which is the only shape in which "does not
		# thrash" has a truth value.
		Rendering/PropertyTests/AcceptanceSceneEvidenceTest.cpp
		Rendering/PropertyTests/EnginePipelineColdSessionTest.cpp
		Rendering/PropertyTests/AnimalBudgetVisualEvidenceTest.cpp
		Rendering/PropertyTests/GroomViewCullTest.cpp
		Rendering/PropertyTests/GroomLodVisualEvidenceTest.cpp
		Rendering/PropertyTests/GroomVegetationStreamingEvidenceTest.cpp
		Rendering/PropertyTests/GroomFibrePropertyTests.cpp
		# #1533: dual scattering -- what a fibre's neighbours pass on. The
		# forward/back split, Zinke's A_b and the coloured coat transmittance,
		# settled in arithmetic. CPU-only: it runs in CI.
		Rendering/PropertyTests/GroomFibreDualScatteringTests.cpp
		# The #1248 bake-off itself. Every number in
		# docs/analysis/groom-coat-self-shadowing-1248.md is an assertion here,
		# so the argument behind the selected representation fails loudly rather
		# than ageing quietly. CPU-only and deterministic: it runs in CI.
		Rendering/PropertyTests/GroomCoatShadowPropertyTests.cpp
		# #1426: a bound coat baked from its drawn pose. The space (a carried
		# strand keeps its neighbours, a bind-pose volume does not), the drift
		# bound and its stale detector, and the cadence sweep whose numbers the
		# rule doc quotes. CPU-only and deterministic: it runs in CI.
		Rendering/PropertyTests/GroomCoatShadowDeformedPropertyTests.cpp
		# #1533: the body marked into the coat's volume. Coat voxels untouched,
		# none beside the body, the casting march bit-identical, a ray into the
		# body stopped. CPU-only and deterministic: it runs in CI.
		Rendering/PropertyTests/GroomCoatBodyPropertyTests.cpp
		Rendering/PropertyTests/ShaderCompilationTest.cpp
		# Issue #691 Phase 3. BindlessShaderPipelineTest pins the toolchain
		# constraint (bindless GLSL cannot enter the Vulkan-SPIR-V pipeline);
		# BindlessHeapGpuTest is the end-to-end GPU proof — a real texture reached
		# through nothing but an integer offset, with poison and the transient ring
		# checked against read-back pixels. Skips cleanly without GL 4.6 or without
		# GL_ARB_bindless_texture.
		Rendering/PropertyTests/BindlessShaderPipelineTest.cpp
		Rendering/PropertyTests/BindlessHeapGpuTest.cpp
		Rendering/PropertyTests/ShaderCompileFailureRecoveryTest.cpp
		# The route a GL program takes to the driver (#1533): GLSL text for a
		# shader that names OLO_GL_GLSL_ROUTE, glShaderBinary SPIR-V otherwise.
		Rendering/PropertyTests/OpenGLShaderRouteTest.cpp
		# The raw-GLSL bindless route (#1565, #1567): identifiers NVIDIA's front end
		# reserves, the per-stage uniform-block budget, and every opted-in program
		# built on the route by the real driver (skips without bindless).
		Rendering/PropertyTests/BindlessRawRouteTest.cpp
		# #1565: the brush and snow-clipmap lanes the terrain colour programs now
		# take as flat varyings, each A/B'd on Forward, Forward+ and Deferred.
		Rendering/PropertyTests/TerrainColourConstantsEvidenceTest.cpp
		Rendering/PropertyTests/WetGroundEvidenceTest.cpp
		Rendering/PropertyTests/AssetPreviewRendererTest.cpp
		Rendering/PropertyTests/MaterialAssetRoundTripTest.cpp
		Rendering/PropertyTests/RendererAttachedTest.cpp
		Rendering/PropertyTests/RendererAttachedIsolationTest.cpp
		Rendering/PropertyTests/RendererSceneStateContractTest.cpp
		Rendering/PropertyTests/TestRenderBackend.cpp
		Rendering/RendererMemoryTrackerTest.cpp
		Rendering/RendererMemoryReportTest.cpp
		Rendering/RendererMemoryBudgetTest.cpp
		Rendering/MaterialCopyTest.cpp
		Rendering/MaterialTransmissionTest.cpp
		Rendering/GltfPhysicalMaterialImportTest.cpp
		Rendering/RendererShutdownTest.cpp
		Rendering/FrameResourceDeletionQueueThreadTest.cpp
		Rendering/RenderPathDriftTest.cpp
		Rendering/VirtualMeshRegistryRejectionTest.cpp
		Rendering/VirtualGeometrySceneCoverageTest.cpp
		Rendering/PropertyTests/RendererAttachedSmokeTest.cpp
		Rendering/PropertyTests/RendererOwnershipTest.cpp
		Rendering/PropertyTests/SceneRenderEvidenceTest.cpp
		Rendering/PropertyTests/LightmapVisualEvidenceTest.cpp
		Rendering/PropertyTests/ClothVisualEvidenceTest.cpp
		Rendering/PropertyTests/ClothCapeVisualEvidenceTest.cpp
		Rendering/PropertyTests/LocomotionVisualEvidenceTest.cpp
		Rendering/PropertyTests/RebindMenuVisualEvidenceTest.cpp
		# Headless-attach stretch of issue #316: hosts the read-only MCP server
		# inside the test binary against the offscreen render-graph FB so
		# olo_screenshot / olo_shader_errors work in the headless visual-verify
		# loop. Header-only host helper (McpHeadlessHost.h); pulls in the real MCP
		# tools (McpTools.cpp + McpScriptApi.cpp) added to the source list below.
		Rendering/PropertyTests/McpHeadlessAttachTest.cpp
		# Pins the #519 "first perf-lever write after scene load doesn't take
		# effect" settle-wait fix: olo_renderer_settings_set now waits out the
		# render-budget throttle transient before returning. Same McpHeadlessHost
		# infra as McpHeadlessAttachTest.cpp above.
		Rendering/PropertyTests/McpPerfSettleTest.cpp
		# #1871: a benchmark capture on a minimized editor stops and names the
		# window instead of waiting out 120 s per frame wait.
		Rendering/PropertyTests/McpBenchmarkCaptureParkedTest.cpp
		Rendering/PropertyTests/AnimationClockThrottleTest.cpp
		# Simulate mode draws the editor overlay (tilemaps, text, UI) Edit mode draws.
		Rendering/PropertyTests/EditorOverlayInSimulateTest.cpp
		Rendering/PropertyTests/WorldTextOrderTest.cpp
		# Every shipped glyph against a reference rasterisation of its outline (#2109).
		Rendering/PropertyTests/SlugGlyphCoverageTest.cpp
		Rendering/PropertyTests/StagedReadbackDeferredTest.cpp
		Rendering/PropertyTests/VideoOverlayVisualEvidenceTest.cpp
		Rendering/PropertyTests/AutoExposureEvidenceTest.cpp
		Rendering/PropertyTests/GLAttachmentBlendOpinionTest.cpp
		Rendering/PropertyTests/GLCubeMapSeamlessTest.cpp
		Rendering/PropertyTests/DecalOITLifecycleEvidenceTest.cpp
		Rendering/PropertyTests/TerrainDataOverlayEvidenceTest.cpp
		Rendering/PropertyTests/GroundMarkEvidenceTest.cpp
		Rendering/PropertyTests/ForestEvidenceTest.cpp
		Rendering/PropertyTests/MountainTerrainEvidenceTest.cpp
		Rendering/PropertyTests/GPUReadbackStatsEvidenceTest.cpp
		Rendering/PropertyTests/TestFailureCapture.cpp
		Rendering/PropertyTests/TestFailureCaptureTest.cpp
		# Cross-test GL-error-state guard (issue #485): a global gtest listener
		# that drains + asserts a clean glGetError() after every test, pinning
		# GL-context pollution to its source. Registered from OloEngineTest.cpp.
		Rendering/PropertyTests/GLErrorStateCheck.cpp
		Rendering/PropertyTests/RendererStateCheck.cpp
		# Cross-test backend guard (issue #1693): fails a test that leaves the
		# API selector or the RenderCommand facade off the process's backend.
		Rendering/PropertyTests/RendererBackendCheck.cpp
		Rendering/PropertyTests/PipelineDeclarationCheck.cpp
		Rendering/PropertyTests/PipelineDeclarationCoverageTest.cpp
		Rendering/PropertyTests/GLErrorStateCheckTest.cpp
		Rendering/PropertyTests/RendererStateCheckTest.cpp
		Rendering/PropertyTests/RendererBackendCheckTest.cpp
		# #1693: the editor's Build Shader Pack on a live renderer, in both processes.
		Rendering/PropertyTests/ShaderPackLiveLibraryTest.cpp
		Rendering/PropertyTests/ModelLoadDeterminismTest.cpp
		Rendering/PropertyTests/DrawIndexedRawOffsetTest.cpp
		Rendering/PropertyTests/TextureSaveRoundTripTest.cpp
		Rendering/PropertyTests/Texture2DArrayRoundTripTest.cpp
		Rendering/PropertyTests/RHIHandleNativeIdentityTest.cpp
		Rendering/PropertyTests/TextureInPlaceReloadTest.cpp
		Streaming/SceneStreamingTest.cpp
		# Issue #1365, loose path: region-load cancellation, byte-budget admission and
		# eviction, and the StreamingSettings budget fields in scene YAML.
		Streaming/SceneStreamerBudgetTest.cpp
		RepresentationStreamingTest.cpp
		InputActionTest.cpp
		# The synthetic-input overlay behind olo_input_inject, and specifically the
		# absolute-vs-relative distinction (#607): an ABSOLUTE override integrates to
		# exactly zero for a delta-consuming mouse-look rig however long it is held
		# (the spike and its mirror cancel), which is why the fix had to be a
		# persistent cursor OFFSET rather than a longer-held override.
		SyntheticInputTest.cpp
		InputRebindControllerTest.cpp
		UI/RuntimeInputRebindMenuTest.cpp
		UI/UIChartTest.cpp
		UI/UIRowWindowTest.cpp
		UI/UIDataTest.cpp
		UI/UICanvasScaleTest.cpp
		UI/UIDrawOrderTest.cpp
		UI/UIShapesTest.cpp
		GamepadTest.cpp
		Networking/NetworkMessageTest.cpp
		Networking/NetworkMessageDispatcherTest.cpp
		Networking/NetworkThreadDispatchTest.cpp
		Networking/NetworkIntegrationTest.cpp
		Networking/ComponentReplicatorTest.cpp
		Networking/ComponentInterpolationRegistryTest.cpp
		Networking/EntitySnapshotTest.cpp
		Networking/NetworkIdentityComponentTest.cpp
		Networking/SnapshotBufferTest.cpp
		Networking/DeltaSnapshotTest.cpp
		Networking/SnapshotInterpolatorTest.cpp
		Networking/InputBufferTest.cpp
		Networking/PredictionReconciliationTest.cpp
		Networking/AuthorityRejectionTest.cpp
		Networking/LagCompensatorTest.cpp
		Networking/InterestManagerTest.cpp
		Networking/RpcMarshallingTest.cpp
		Networking/EntityLifecycleTest.cpp
		Networking/NetworkScriptBindingCoverageTest.cpp
		Networking/LockstepTest.cpp
		Networking/P2PRollbackTest.cpp
		Networking/SessionLobbyTest.cpp
		# MMO Networking Tests (Phases 8-14)
		Networking/SpatialGridTest.cpp
		Networking/ZoneServerTest.cpp
		Networking/ZoneHandoffTest.cpp
		Networking/InstanceLayerTest.cpp
		Networking/ChatTest.cpp
		Networking/PersistenceTest.cpp
		Networking/MMOOptimizationTest.cpp
		# Task / Scheduler config tests
		Task/SchedulerConfigTest.cpp
		Task/LocalQueueTest.cpp
		Task/ParallelForContextTest.cpp
		Task/GameThreadCallTest.cpp
		# Localization tests
		LocalizationTest.cpp
		# Dialogue system tests
		DialogueVariablesTest.cpp
		DialogueTreeSerializationTest.cpp
		DialogueTreeFloatValidationTest.cpp
		DialogueSystemTest.cpp
		# Shader Graph Tests
		ShaderGraph/ShaderGraphTest.cpp
		ShaderGraph/ShaderGraphCompilerTest.cpp
		ShaderGraph/ShaderGraphSerializationTest.cpp
		ShaderGraph/ShaderGraphCommandTest.cpp
		# Serialization Tests
		Serialization/ArchiveExtensionsTest.cpp
		Serialization/StreamHelpersTest.cpp
		Serialization/MeshBinarySerializerTest.cpp
		Serialization/SceneBinarySidecarTest.cpp
		Serialization/AtmosphereComponentsPersistenceTest.cpp
		Serialization/MeshAssetSerializerTest.cpp
		Serialization/SoundGraphSerializerTest.cpp
		Serialization/VisualScriptSerializerTest.cpp
		Scripting/VisualScriptVMTest.cpp
		Scripting/VisualScriptNodeLibraryTest.cpp
		Scripting/ComponentFieldRegistryTest.cpp
		Serialization/SoundConfigSerializerTest.cpp
		# Issue #1635: a failed asset save reaches the importer, the asset manager and the pack build.
		Serialization/AssetSerializerFailedWriteTest.cpp
		Serialization/EnvironmentSerializerTest.cpp
		Serialization/FontAssetPackSerializerTest.cpp
		Serialization/NestedStructSerializerCodegenTest.cpp
		Serialization/ContainerSerializerCodegenTest.cpp
		Serialization/Vec3ClampSerializerCodegenTest.cpp
		# SaveGame Tests
		SaveGame/SaveGameFileTest.cpp
		SaveGame/MaterialOverridesSaveLoadTest.cpp
		SaveGame/SaveGameManagerTest.cpp
		SaveGame/SaveGameIntegrationTest.cpp
		SaveGame/SaveGameStartupTest.cpp
		SaveGame/SaveGameInTickLoadTest.cpp
		SaveGame/SaveGameIncompatibleSaveTest.cpp
		SaveGame/QuickSaveSlotTest.cpp
		SaveGame/SaveGameFormatGuardTest.cpp
		SaveGame/SaveGameComponentSerializerCoverageTest.cpp
		SaveGame/BoidComponentSaveLoadSanitizeTest.cpp
		SaveGame/FoliageLeafMaterialSaveLoadTest.cpp
        SaveGame/FoliageWindSaveLoadTest.cpp
		SaveGame/FoliageHabitatRulesSaveLoadTest.cpp
		SaveGame/GroomFibreMaterialSaveLoadTest.cpp
		SaveGame/GroomCoatShadowSaveLoadTest.cpp
		SaveGame/GroomSceneShadowSaveLoadTest.cpp
		SaveGame/AnimationClipRequestSaveLoadTest.cpp
		SaveGame/InstancePlacementSaveLoadTest.cpp
		Scripting/CrowdManagedBindingTest.cpp
		Scripting/KestrelBuildModeTest.cpp
		Scripting/KestrelHudSeamTest.cpp
		Scripting/ScriptInstanceGcTest.cpp
		SaveGame/BoneAttachmentSaveLoadTest.cpp
		SaveGame/PlayComponentsSaveLoadTest.cpp
		SaveGame/FoliageInteractionSaveLoadTest.cpp
		# #1533: FoliageLayer::CastShadows round-trips, and an older file casts.
		SaveGame/FoliageShadowCasterSaveLoadTest.cpp
		SaveGame/FoliageLodTransitionSaveLoadTest.cpp
		SaveGame/StubTexture2D.h
		SaveGame/TerrainMaterialSaveLoadTest.cpp
		SaveGame/AuthoredFieldsSaveLoadTest.cpp
		SaveGame/DestructibleComponentSaveLoadSanitizeTest.cpp
		SaveGame/SaveFileWorldDatabaseTest.cpp
		# Navigation Tests
		NavMeshTest.cpp
		HeadlessTest.cpp
		# Animation State Machine & Blend Tree Tests
		AnimationStateMachineTest.cpp
		AnimationSystemTest.cpp
		BlendTreeTest.cpp
		Animation/AimIKSolverTest.cpp
		Animation/FABRIKSolverTest.cpp
		Animation/LimbIKSolverTest.cpp
		Animation/BlendUtilsTest.cpp
		Animation/OneShotBlendTest.cpp
		Animation/SpringBoneSolverTest.cpp
		Animation/NoiseSolverTest.cpp
		Animation/AnimationRetargetTest.cpp
		Animation/AnimationGraphBoneMappingTest.cpp
		Animation/RootMotionTest.cpp
		Animation/FootIKTest.cpp
		# Cinematic Sequencer Tests
		Cinematic/CinematicCurveTest.cpp
		Cinematic/CinematicPlayerTest.cpp
		Cinematic/CinematicSerializerTest.cpp
		Cinematic/CinematicEditTest.cpp
		# Procedural Terrain Generation Tests
		Terrain/DriftIslandSplatCoverageTest.cpp
		Terrain/TerrainGeneratorTest.cpp
		Terrain/CorridorMaskTest.cpp
		Terrain/TerrainLayerTextureContractTest.cpp
		Terrain/TerrainLodMetricTest.cpp
		Terrain/TerrainProfileTest.cpp
		Terrain/TerrainShadowLodTest.cpp
		Terrain/TerrainDataOverlayTest.cpp
		Rendering/DecalPatternContractTest.cpp
		Terrain/GroundMarkTest.cpp
		Rendering/DecalReceiverFacingContractTest.cpp
		Terrain/TerrainVirtualTextureTest.cpp
		Terrain/TerrainAuthoringReadbackTest.cpp
		Terrain/VoxelGreedyMesherTest.cpp
		Terrain/VoxelEditTest.cpp
		Terrain/TerrainVoxelAuthoredStateTest.cpp
		Terrain/VoxelEditRemeshTest.cpp
		Terrain/VolumetricChunkWindowTest.cpp
		# Real-world elevation import (#1732)
		Terrain/ElevationImportTest.cpp
		Terrain/GeoTiffInventoryTest.cpp
		Terrain/ForestTest.cpp
		Terrain/FoliageKindsTest.cpp
		Terrain/KestrelSliceTerrainTest.cpp
		Terrain/TerrainFormTest.cpp
		Terrain/TerrainSunVisibilityTest.cpp
		Asset/KestrelArtPipelineTest.cpp
		# Morph Target Tests
		MorphTargetTest.cpp
		# AI Behavior Tree & FSM Tests
		BehaviorTreeTest.cpp
		StateMachineTest.cpp
		# AI GOAP (Goal-Oriented Action Planning) Tests
		AI/GoapTest.cpp
		# AI Sight-Perception Tests
		AI/PerceptionMathTest.cpp
		# AI flocking / boids spatial hash (#731)
		AI/FlockSpatialHashTest.cpp
		# Scene spatial acceleration structure (#430)
		SpatialAccelerationTest.cpp
		# Inventory Tests
		InventoryTest.cpp
		ItemDatabaseFloatValidationTest.cpp
		# Quest Tests
		QuestSystemTest.cpp
		QuestDatabaseFloatValidationTest.cpp
		# Gameplay event bus
		GameplayEventBusTest.cpp
		# Auto-Save Tests
		AutoSaveTest.cpp
		# Quality Tiering Tests
		QualityTieringTest.cpp
		# PerformanceProfiler Tests
		PerformanceProfilerTest.cpp
		CpuScopeRingTest.cpp
		# TransformComponent Tests
		TransformComponentTest.cpp
		Scene/WorldTransformPropagationBenchmarkTest.cpp
		# System scheduler dependency-graph derivation (issue #453)
		Scene/SceneLightmapGatherTest.cpp
		Scene/SceneLightmapStalenessTest.cpp
		# A parented local light shines from its world pose (#1707)
		Scene/LocalLightWorldPoseTest.cpp
		# A parent-local pose cannot reach a world-space placement consumer (#1797)
		Scene/WorldPoseContractTest.cpp
		# What the editor's selection outline covers (#1533)
		Scene/SelectionOutlineSetTest.cpp
		Scene/AnimalSchedulerContractTest.cpp
		Scene/AnimalSchedulingCensusTest.cpp
		Scene/SystemSchedulerTest.cpp
		Scene/PickVolumesTest.cpp
		# Destroying one entity must not cost another its live sound or video.
		Scene/ComponentPoolMoveTest.cpp
		# Floating-origin / origin-rebasing math (issue #429)
		Scene/WorldOriginRebaseTest.cpp
		# Runtime scene load/switch resolution + loading (issue #642)
		Scene/SceneTransitionTest.cpp
		Scene/SceneStartWithoutHostTest.cpp
		Scene/SceneRenderSettingsActivationTest.cpp
		# ParticleSystemComponent undo equality: authored settings only (issue #1412)
		Scene/ParticleSystemComponentUndoEqualityTest.cpp
		# Inspector undo state machine: undo/redo and outside writes are not edits
		Scene/ComponentEditTrackerTest.cpp
		# Shipped-game project mount + asset-relative script path contract (issue #642)
		RuntimeProjectMountTest.cpp
		ProjectSelectionTest.cpp
		# Native game module (issue #1731): registry, project refusal, component touch-points,
		# commands and state views, with a module the tests define. Kestrel-Tests covers KESTREL's.
		GameModule/GameModuleTest.cpp
		GameModule/GameModuleTestModule.h
		# Build target platform contract: naming, host-only support, fail-loud gate (issue #891)
		Build/GameBuildPipelineTest.cpp
		# Floating-origin rebase cost characterization over N entities (issue #613)
		Scene/WorldOriginRebaseBenchmarkTest.cpp
		# Physics3D mesh mass-properties (divergence-theorem volume + centroid)
		JoltShapesMeshMassPropertiesTest.cpp
		# Physics3D cloth soft-body shared-settings contract (issue #460)
		ClothSharedSettingsTest.cpp
		# Physics3D mesh collider cache invalidation
		MeshCookingFactoryCacheTest.cpp
		# StaticMesh GenerateColliders flag -> generated MeshColliderAsset (cook + raycast)
		StaticMeshColliderGenerationTest.cpp
		# CrashReporter / platform handlers (Windows SEH + Linux signal hooks)
		Debug/CrashReporterTest.cpp
		# RendererProfiler frame-time/CPU/GPU-wait alignment (#519)
		Debug/RendererProfilerTest.cpp
		# Gameplay Ability Tests
		Gameplay/GameplayAbilityTest.cpp
		# RPG progression tests (issue #635): experience curve / skill tree /
		# character class assets + serializers, the ProgressionSystem tick
		# semantics, and the ActiveEffectsContainer cleanup overloads that make
		# infinite skill passives revocable.
		Gameplay/ExperienceCurveTest.cpp
		Gameplay/SkillTreeDatabaseTest.cpp
		Gameplay/CharacterClassDatabaseTest.cpp
		Gameplay/ActiveEffectsCleanupTest.cpp
		Gameplay/ProgressionSystemTest.cpp
		Gameplay/PlayerRigTest.cpp
		Gameplay/StrategyCameraTest.cpp
		Gameplay/WeaponStateTest.cpp
		# Content Browser Tests
		ContentBrowser/DirectoryTreeTest.cpp
		ContentBrowser/ContentBrowserItemTest.cpp
		# oloctl, the generated CLI frontend over the automation registry (#1125).
		# Its transport-free core is pulled in by path, the same way the editor MCP
		# dispatch core above is: the tests then drive the REAL RunCli against a bare
		# AutomationRegistry (OloCtl/RegistryCommandSource.h, header-only) and assert
		# that registering a command makes it appear in the CLI. McpHttpCommandSource
		# is deliberately NOT here -- it is the one TU that needs a socket.
		OloCtl/OloCtlCatalogueTest.cpp
		OloCtl/OloCtlCommandTreeTest.cpp
		OloCtl/OloCtlArgumentBinderTest.cpp
		OloCtl/OloCtlRunnerTest.cpp
		OloCtl/OloCtlGeneratedSurfaceTest.cpp
		${OLOCTL_CORE_SOURCES}
		# MCP JSON-RPC dispatch / framing tests (issue #306 item D). The dispatch
		# core lives in the OloEditor target, so pull its single httplib-free-at-
		# the-seam translation unit into the test binary (cpp_httplib is linked
		# below). McpServerPanel.* (ImGui) is NOT needed.
		MCP/McpDispatchTest.cpp
		# The registry McpServer adapts (issue #1123). Three TUs, all
		# transport-free: the command registry, the result type, and the
		# input-schema validator that used to sit inside McpServer.cpp.
		# The one command/result serializer every frontend goes through (#1125):
		# tools/list, tools/search, the gateway and oloctl all call it, so none of
		# them can drift on what a command looks like or what a result looks like.
		# Prefab instantiate / unpack / override query / apply / revert / create
		# (issue #1129). The cross-scene undo entry is the reason this has its own
		# test: an apply writes into the prefab asset's own Scene, so a fixture
		# with a real Project + EditorAssetManager is what proves one Ctrl-Z takes
		# the prefab, the file and every re-synced instance back together.
		# AutomationPrefabCommands.cpp, AutomationGroomCommands.cpp and
		# Groom/GroomBindingAuthoring.cpp used to be listed here as OloEditor sources this
		# target recompiled. They come from OloEditorCore now (#1314) — see the
		# target_link_libraries below. The groom pair arrived on master while that
		# refactor was in flight, so they were moved into OLO_EDITOR_CORE_SOURCES rather
		# than re-added here; the reason they are needed is unchanged (this target links
		# McpTools.cpp, which registers olo_groom_bind).
		# Structured build invocation (issue #1163). RegisterBuiltinCommands
		# composes it, so the test binary needs the TU to link at all; its pure
		# core is covered by McpAutomationBuildTest below.
		# The editor command registry (issue #1131): the declared action table
		# joined with the live registry, plus pause/step/gizmo/shader-pack. The
		# actions reach the editor only through EditorMcpContext hooks, so the
		# test drives fakes and never opens a window.
		# Asset query / safe CRUD / import (issue #1128). The index is editor-free
		# and AssetManager-free by construction, which is what lets the tests drive
		# it against a temp directory with no project and no registry.
		# Atomic multi-command transactions (issue #1127). The layer is
		# transport-free and editor-free at the seam -- it reaches the editor only
		# through IAutomationHost and CommandHistory -- so the tests drive real
		# batches against a scene with no server and no GL context.
		# The publish side of the automation event bus (issue #1131):
		# AutomationRegistry::RunHandler publishes command completions through
		# it, so every target that links the registry needs it.
		MCP/McpAutomationTransactionTest.cpp
		MCP/McpAutomationAssetIndexTest.cpp
		MCP/McpAutomationAssetCommandsTest.cpp
		MCP/McpAutomationComponentsTest.cpp
		MCP/McpAutomationEntitiesTest.cpp
		MCP/McpAutomationPrefabCommandsTest.cpp
		MCP/McpAutomationSceneLifecycleTest.cpp
		# The automation event bus (issue #1131): publishers, the completion rule,
		# olo_events_wait's cursor model, and CommandHistory's dirty edge.
		MCP/McpAutomationEventsTest.cpp
		MCP/McpAutomationEditorCommandsTest.cpp
		MCP/McpMainThreadMarshalTest.cpp
		MCP/McpParticleStatsTest.cpp
		# The outbound stdio MCP client (#673 Tier 1): McpServer's connection-
		# ownership members + the McpClientConnection protocol layer live here.
		# The Win32 pipe transport is compiled but never spawned by unit tests —
		# they inject in-memory fake transports (McpClientStdioTest.cpp).
		# Headless-attach stretch (issue #316): McpHeadlessAttachTest hosts the
		# REAL tool surface (RegisterBuiltinTools) against the offscreen FB, so it
		# needs the actual tool TUs too. These are editor-decoupled — they include
		# only OloEngine headers + the header-only MCP/* helpers — so they compile
		# cleanly into the test binary (which links OloEngine). McpScriptApi.cpp
		# supplies BuildScriptApiDigest, referenced by McpToolsScripting.cpp.
		# McpTools.cpp is the composition point; the per-domain TUs carry the
		# actual handlers + registrations (issue #357 split of the monolith).
		# The generated writable-field registry TU (McpGenericFieldWrite.h's
		# Registry() definition). Compiled once here instead of inline in every
		# includer — the inline form OOM'd clang-cl Release+ASan on this very
		# target's McpToolsScene.cpp.obj once the registry crossed ~100 components.
		# Conditionally blanked above (issue #822) so it can join the heavy-compile
		# file set instead when the pool is available.
		# Structured test execution and whole-project validation (issue #1130).
		# RegisterBuiltinCommands composes both, so the test binary needs the TUs
		# to link at all; their pure cores are covered by McpTestExecutionTest /
		# McpProjectValidationTest below.
		# The capability-discovery gateway (#1124): olo_capability / olo_tool_search /
		# olo_tool_describe / olo_tool_execute. Registration-only from the tests'
		# point of view, like the rest of this list — but its handlers are pure
		# registry reads with no MarshalRead, so McpExposureProfileTest drives them
		# for real over the dispatch seam.
		# Consented MCP synthetic-input WRITE tool: olo_input_inject (#607) — click /
		# drag / key / text into the running editor so an agent can verify an
		# interactive handler actually FIRES. Same dispatch seam (session write gate +
		# inputSchema enforcement at McpServer.cpp) plus the pure core
		# (MCP/McpInputInject.h: key-name mapping, coordinate-space math, and the
		# frame-quantized plan whose timing decides whether an injected click is seen
		# at all). The injection ACTION is a context hook (ImGui/GLFW in the editor),
		# so the test injects a fake and never opens a window. Header-only on the
		# editor side, so no extra editor TU is pulled in.
		MCP/McpInputInjectTest.cpp
		# The editor-liveness predicate every capture/injection tool now consults
		# (#607): a MINIMIZED editor parks its update loop, so injection never drains
		# and captures silently go stale — with HTTP 200 and no clue, because
		# MarshalRead keeps working. Header-only (MCP/McpEditorLiveness.h).
		MCP/McpEditorLivenessTest.cpp
		# What a frame wait does on such a window: give up (#1871) or use its budget.
		MCP/McpFrameWaitTest.cpp
		# The camera and viewport a tool borrows come back when its call is
		# cancelled, and a stale frame never becomes a golden. Real handlers.
		MCP/McpBorrowedViewTest.cpp
		# Pure JSON / Mermaid / DOT shaping behind olo_scheduler_graph (#607): the
		# gameplay SystemScheduler's DERIVED dependency graph, including which
		# Parallelizable systems may actually overlap (a missing edge is invisible in
		# the sequential order and only becomes a race under the parallel executor).
		# Header-only (MCP/McpSchedulerGraph.h), no extra editor TU pulled in.
		MCP/McpSchedulerGraphTest.cpp
		# Pure JSON shaping behind olo_streaming_stats (#1365): unknown sizes are null,
		# not zero. Header-only (MCP/McpStreamingStats.h).
		MCP/McpStreamingStatsTest.cpp
		# Pure reasoning behind olo_physics_why_no_collision (#306 item A). Header-
		# only (MCP/McpPhysicsExplain.h), so no extra editor TU is pulled in.
		MCP/McpPhysicsExplainTest.cpp
		MCP/McpPhysics2DTest.cpp
		# Pure reasoning behind olo_render_why_not_visible (#306 item A, rendering
		# half). Header-only (MCP/McpRenderExplain.h), no extra editor TU pulled in.
		MCP/McpRenderExplainTest.cpp
		# Structured test execution (#1130): gtest report parsing, the
		# OLO_TEST_LAYER classification merge, and the reconciliation that makes a
		# partial run an error. Header-only (MCP/McpTestExecution.h) — nothing here
		# launches a child process.
		# Structured build invocation (#1163): the target/config/build-dir
		# tables that are also the injection boundary, compiler-diagnostic
		# parsing, the build-lock transcript reader, and the freshness verdict
		# that refuses to read a zero exit code as evidence of a build.
		# Header-only (Automation/AutomationBuildInvocation.h) — nothing here
		# launches a child process or takes the lock.
		MCP/McpAutomationBuildTest.cpp
		MCP/McpTestExecutionTest.cpp
		# Whole-project validation report shaping (#1130). Header-only
		# (MCP/McpProjectValidation.h), no extra editor TU pulled in.
		MCP/McpProjectValidationTest.cpp
		# Pure image-diff core behind olo_render_compare_golden (#316 Part 4).
		# Header-only (MCP/McpGoldenCompare.h), no extra editor TU pulled in.
		MCP/McpGoldenCompareTest.cpp
		# Pure per-command / per-stage frame-breakdown shaping behind
		# olo_render_frame_breakdown (#306 item D, bullet 2). Header-only
		# (MCP/McpFrameBreakdown.h), no extra editor TU pulled in.
		MCP/McpFrameBreakdownTest.cpp
		# The one-shot capture wait behind olo_render_frame_breakdown and
		# olo_perf_capture_frame withdraws a capture it stopped waiting for
		# (#1504). Header-only (MCP/McpFrameCaptureWait.h).
		MCP/McpFrameCaptureWaitTest.cpp
		# Pure per-pass GPU/CPU timings shaping behind olo_perf_pass_timings
		# (#316: split whole-frame GPU time by render-graph pass). Header-only
		# (MCP/McpPassTimings.h), no extra editor TU pulled in.
		MCP/McpPassTimingsTest.cpp
		Rendering/GpuTimingValidityTest.cpp
		Rendering/BenchmarkCommitShaTest.cpp
		Rendering/BenchmarkExportValidityTest.cpp
		Rendering/PropertyTests/GpuTimingPoolEvidenceTest.cpp
		Rendering/PropertyTests/RendererMemoryAccountingEvidenceTest.cpp
		Rendering/PropertyTests/RendererMemoryAdmissionEvidenceTest.cpp
		# The copy ledger's per-cell export report and the attachment-view
		# migration's freshness and lifetime contract (#1332).
		Rendering/PropertyTests/RenderTargetExportEvidenceTest.cpp
		# Pure per-scope CPU timings shaping behind olo_perf_cpu_scopes (#519,
		# first slice: expose PerformanceProfiler's per-scope CPU timings, incl.
		# the Distribution-build "unavailable" degradation). Header-only
		# (MCP/McpCpuScopes.h), no extra editor TU pulled in.
		MCP/McpCpuScopesTest.cpp
		MCP/McpCpuScopeRingTest.cpp
		# The slowest-frames selection behind olo_perf_frame_history's worst list
		# (#1533). Header-only (MCP/McpFrameHistory.h), no extra editor TU pulled in.
		MCP/McpFrameHistoryTest.cpp
		# Pure JSON / Mermaid topology shaping behind olo_render_graph_topology_export
		# (#316 Part 4, LLM-analysis exports). Header-only (MCP/McpRenderGraphTopology.h),
		# no extra editor TU pulled in.
		MCP/McpRenderGraphTopologyTest.cpp
		# Pure octahedral-normal decode / depth linearization / per-channel shaping
		# behind olo_render_probe_pixel (#607: the per-pixel numeric G-Buffer readout),
		# plus the space:"viewport"/"texel" coordinate mapping + mappedCoord echo
		# (#607 GTAO-hunt slice). Header-only (MCP/McpRenderProbePixel.h), no extra
		# editor TU pulled in.
		MCP/McpRenderProbePixelTest.cpp
		# Pure bit-exact unique-value histogram / finite min-max-mean math behind
		# olo_render_target_stats (#607: 1-ULP corruption an 8-bit PNG hides).
		# Header-only (MCP/McpRenderTargetStats.h), no extra editor TU pulled in.
		MCP/McpRenderTargetStatsTest.cpp
		# Pure version-group / consumed-but-unbacked shaping + the bit-exact
		# float-buffer compare behind olo_render_validate (#607). Header-only
		# (MCP/McpRenderValidate.h), no extra editor TU pulled in.
		MCP/McpRenderValidateTest.cpp
		# Pure light-grid aggregation (per-slice / per-cluster histogram, overflow +
		# empty cluster counts) behind olo_cluster_grid_stats (#607). Header-only
		# (MCP/McpClusterGridStats.h), no extra editor TU pulled in.
		MCP/McpClusterGridStatsTest.cpp
		# Pure availability/freshness + JSON shaping behind the VSM, classic-mesh
		# LOD and DDGI probe-stat diagnostics (#607). Header-only MCP cores; no
		# renderer or editor TU is pulled into these tests.
		MCP/McpVirtualShadowMapStatsTest.cpp
		MCP/McpRenderLODStatsTest.cpp
		MCP/McpRayTracingStatsTest.cpp
		MCP/McpGpuSceneStatsTest.cpp
		MCP/McpDDGIProbeStatsTest.cpp
		# Pure froxel <-> world mapping (the shaders' exponential z-slice
		# distribution + view-ray secant scaling) behind olo_froxel_fog_probe (#607,
		# relates to #435). Header-only (MCP/McpFroxelFogProbe.h), no extra editor TU.
		MCP/McpFroxelFogProbeTest.cpp
		# Pure JSON shaping behind olo_gpu_readback_stats (#721) — in particular
		# that a raised overflow flag reaches the top of the response instead of
		# being derivable only by reading the counters. Header-only
		# (MCP/McpGpuReadbackStats.h), no extra editor TU pulled in.
		MCP/McpGpuReadbackStatsTest.cpp
		# Pure JSON shaping behind olo_frame_graph_declaration_stats (#607, from
		# #1333): a stale-cache detection reaches the top level, and with verify
		# mode off a zero count is reported as unchecked rather than clean.
		# Header-only (MCP/McpFrameGraphDeclarationStats.h).
		MCP/McpFrameGraphDeclarationStatsTest.cpp
		# Request parsing, BCn refusal, row mapping and raw/encoded/linear texel
		# shaping behind olo_texture_probe (#607, from #1078). Header-only
		# (MCP/McpTextureProbe.h).
		MCP/McpTextureProbeTest.cpp
		# Buffer selection (a shared binding is an error, not a guess), range
		# checks, decoding, and SSBO_* name coverage against ShaderBindingLayout.h
		# behind olo_gpu_buffer_read (#607, from #1105). Header-only
		# (MCP/McpGpuBufferRead.h).
		MCP/McpGpuBufferReadTest.cpp
		# Pure array-layer selection behind olo_render_capture_target's 'layer'
		# argument (#607): the CSM cascade array / shadow-atlas raw-depth views, and
		# the "a layer view must not silently capture layer 0" rule. Header-only
		# (MCP/McpShadowCapture.h), no extra editor TU pulled in.
		MCP/McpShadowCaptureLayerTest.cpp
		# Pure parse / reject / meta shaping behind the shared 'region' {x,y,w,h}
		# argument on olo_render_capture_target + olo_screenshot (#607: native-
		# resolution capture, so a pixel-scale artifact can be measured on 1:1
		# pixels instead of a maxWidth-resampled image). Header-only
		# (MCP/McpCaptureRegion.h), no extra editor TU pulled in.
		MCP/McpCaptureRegionTest.cpp
		# The sandboxed capture directory behind olo_screenshot's optional 'path'
		# (#607). The argument is a NAME under assets/mcp-captures/, not a path:
		# absolute paths, '..' and drive letters are rejected rather than
		# sanitised, which is what keeps an unauthenticated localhost diagnostics
		# server from having an arbitrary-write primitive. Header-only
		# (MCP/McpCapturePath.h), no extra editor TU pulled in.
		MCP/McpCapturePathTest.cpp
		# Request parsing and result shaping behind olo_rt_trace_ray (#607) —
		# the editor-side half of #978's RT probe. The trace itself is Vulkan-only
		# and pinned on a device by RayTracingDeviceTest; what is pinnable here is
		# what a caller can observe: a malformed ray is REFUSED rather than traced
		# (undefined behaviour at rayQueryInitializeEXT, not a miss), a miss is a
		# first-class answer, and unavailable/pending/answered stay apart.
		# Header-only (MCP/McpRayTraceRay.h), no extra editor TU pulled in.
		MCP/McpRayTraceRayTest.cpp
		# The post-process / AO / fog field table + coercion / clamp / enum-token
		# core behind olo_postprocess_settings_get / _set (#607: the GTAO-vs-SSAO
		# A/B that could not be driven from an agent session at all). Header-only
		# (MCP/McpPostProcessSettings.h), no extra editor TU pulled in.
		MCP/McpPostProcessSettingsTest.cpp
		# Process-global accessibility settings schema / strict parsing / engine
		# sanitization behind olo_accessibility_get / _set (#607). Header-only
		# editor seam; no McpTools or EditorLayer TU is pulled in.
		MCP/McpAccessibilityTest.cpp
		# Pure request validation and pending/hit/miss/overflow result shaping
		# behind olo_terrain_pick (#607); editor camera and GPU dispatch stay out.
		MCP/McpTerrainPickTest.cpp
		# The viewport ray source shared by olo_terrain_pick and olo_rt_trace_ray
		# (#607): top-left pixel convention, pixel-through-caller-size, and the
		# unprojection EditorLayer::BuildMouseRay delegates to. Header-only
		# (MCP/McpViewportRay.h).
		MCP/McpViewportRayTest.cpp
		# Unified diagnostics event ring buffer behind olo_events_tail (#306 item B).
		# Header-only engine facility (Debug/DiagnosticsEventLog.h, compiled into
		# OloEngine), so no extra editor TU is pulled in.
		MCP/McpEventsTailTest.cpp
		# Event -> MCP-notification -> SSE-frame serialization behind the GET /mcp
		# server-push stream (#306 item B). Header-only (MCP/McpEventStream.h,
		# DiagnosticsEventLog + nlohmann::json only), so no extra editor TU is pulled in.
		MCP/McpEventStreamTest.cpp
		# Pure result-shaping behind olo_shader_reload (#316 Part 4). Header-only
		# (MCP/McpShaderReload.h, depends only on the engine's ShaderCompilationStatus
		# enum), so no extra editor TU is pulled in.
		MCP/McpShaderReloadTest.cpp
		# Pure result-shaping behind olo_perf_pipeline_readiness (#1345). Header-only
		# (MCP/McpPipelineReadiness.h + the engine's PipelineReadiness.h).
		MCP/McpPipelineReadinessTest.cpp
		# Argument parsing + reply shape behind olo_memory_budget_set (#1343), and
		# the tool's registered gating. Header-only core (MCP/McpMemoryBudget.h).
		MCP/McpMemoryBudgetTest.cpp
		# Pure name tables + result-shaping behind olo_render_toggle_pass /
		# olo_render_set_debug_view (#316 Part 4). Header-only (MCP/McpRenderOverrides.h,
		# nlohmann::json + stdlib only), so no extra editor TU is pulled in.
		MCP/McpRenderOverridesTest.cpp
		# Tool behavioural annotations + title serialization and tool-name validation
		# (#357 Tier 1). Exercises HandleToolsList / RegisterTool / IsValidToolName in
		# the McpServer.cpp TU already pulled in above; no extra editor TU is needed.
		MCP/McpToolAnnotationsTest.cpp
		# Structured/typed tool output: outputSchema in tools/list, structuredContent
		# in tools/call, and redaction of the typed result (#357 Tier 2 P2). Exercises
		# HandleToolsList / HandleToolsCall / ToolResult::Structured in the McpServer.cpp
		# TU already pulled in above; no extra editor TU is needed.
		MCP/McpStructuredOutputTest.cpp
		# Resource links + the dynamic (copy-on-write) resource registry (#673
		# Tier 1): the binary `blob` contents variant of resources/read, ephemeral
		# capture publish/eviction + notifications/resources/list_changed, the
		# held-snapshot-survives-eviction property, and the resource_link content
		# block incl. redaction. Exercises the McpServer.cpp TU already pulled in
		# above; no extra editor TU is needed.
		MCP/McpResourceLinkTest.cpp
		# OutputSchema adoption guard over the REAL builtin tool surface (#673
		# Tier 1 sweep): registration-only (no tools/call, so no handler runs and
		# no game thread / GL is needed) — asserts every declared outputSchema is
		# a well-formed open object and pins the set of schema-declaring tools.
		# Uses the McpTools*.cpp TUs already pulled in above.
		MCP/McpOutputSchemaCoverageTest.cpp
		# Tool exposure profiles + the discovery gateway (#1124): the profile
		# arithmetic (MCP/McpExposure.h, pure), the core-set-vs-registry pin, the
		# tools/list BYTE CEILING that stops the catalogue silently growing back to
		# ~66k tokens, and the gateway round-trip (capability -> search -> describe ->
		# execute). Registration-only against the real surface; the execute /
		# consent-gate round-trips drive fake tools over the dispatch seam.
		MCP/McpExposureProfileTest.cpp
		# Audience-tagged content blocks (#673 Tier 2): the ToolResult::AnnotateBlock /
		# StructuredDualAudience mechanism + the ToolDef::DualAudienceContent
		# re-shaping in HandleToolsCall (fake tools over the dispatch seam), the pure
		# Markdown renderer (MCP/McpAudienceReport.h), and the adoption ratchet over
		# the REAL builtin surface — registration-only like the outputSchema guard
		# above, so no handler runs and no game thread / GL is needed.
		MCP/McpAudienceBlocksTest.cpp
		# JSON-Schema builder DSL + byte-identical equivalence with the migrated tool
		# schema literals (#357 Tier 2 P4). Header-only (MCP/McpSchemaBuilder.h,
		# nlohmann::json + stdlib only), so no extra editor TU is pulled in.
		MCP/McpSchemaBuilderTest.cpp
		# Server-side inputSchema enforcement for tools/call: McpServer::ValidateArguments
		# (the pure validator) + HandleToolsCall rejecting malformed calls with a
		# field-naming kInvalidParams (#357 conformance / #306 item D hardening).
		# Exercises the McpServer.cpp TU already pulled in above plus the header-only
		# schema-builder DSL; no extra editor TU is needed.
		MCP/McpInputValidationTest.cpp
		# Progress notifications + request cancellation (#357 item B): the
		# transport-agnostic notification sink on ProcessRequestBody, the in-flight
		# cancellation registry behind notifications/cancelled, and the SSE-upgraded
		# POST response over a real localhost socket (httplib client + server).
		# Exercises the McpServer.cpp TU already pulled in above.
		MCP/McpProgressCancelTest.cpp
		# Script-defined MCP tools, Lua v1 (#357; ADR 0005): sandboxed registration
		# from a temp directory of .lua files, schema-enforced dispatch, sandbox
		# escape containment, the watchdog, and the read-only olo.call_tool bridge.
		# Pulls the editor-decoupled McpScriptTools.cpp TU (sol2 + engine only).
		MCP/McpScriptToolsTest.cpp
		# The registry-merge trust seam for tools bridged from an OUTBOUND MCP
		# client connection (#673 Tier 1): ReplaceClientTools validate-and-reject,
		# the reserved ext.<alias>.* namespace, the forced authority posture
		# (ProjectWrite + open-world annotations), per-alias replace semantics
		# coexisting with native/script tools, and External-marked consent
		# prompts. Exercises the McpServer.cpp TU already pulled in above.
		MCP/McpClientToolsTest.cpp
		# The outbound stdio client's protocol + lifecycle layer (#673 Tier 1):
		# handshake, bridged round-trip, timeouts, child death, disconnect, and
		# the polite -32601 to child-initiated requests — all through in-memory
		# fake transports (McpClient.cpp TU pulled in above; no process spawn).
		MCP/McpClientStdioTest.cpp
		# MCP protocol surface from #607: tool + serverInfo `icons` (SEP-973), the
		# now-true capabilities.tools.listChanged, and the copy-on-write tool-registry
		# snapshot the live script-tool reload rests on. Exercises the McpServer.cpp TU
		# already pulled in above; no extra editor TU.
		MCP/McpProtocolIconsTest.cpp
		# First consented, undoable MCP WRITE tool: olo_set_collision_layer (#306
		# item C, first slice). Exercises the session write gate + inputSchema
		# enforcement at the McpServer.cpp dispatch seam, and the shared apply core
		# (MCP/McpSetCollisionLayer.h). Header-only on the editor side (the schema
		# DSL + the header-only UndoRedo CommandHistory), so no extra editor TU is
		# pulled in — it links the engine Scene/ECS already in the test binary.
		MCP/McpConsentedWriteTest.cpp
		MCP/McpDocsCoverageTest.cpp
		# Generic consented, undoable MCP WRITE tool: olo_entity_set_field + its read
		# companion olo_entity_list_fields (#306 item C, second slice). Same seams as
		# McpConsentedWriteTest.cpp — the session write gate + inputSchema enforcement
		# at the McpServer.cpp dispatch seam, and the shared reflect+coerce+apply core
		# (MCP/McpGenericFieldWrite.h; its Registry() links from the
		# McpFieldRegistry.cpp TU pulled in above).
		MCP/McpGenericFieldWriteTest.cpp
		# The GENERATED writable-field registry behind those two tools (#607):
		# OloHeaderTool emits MCP/Generated/McpFieldRegistry.Generated.inl from the same
		# component data-member scan that drives the scene serializer, including the
		# sub-object descent that makes a field nested inside a non-POD member
		# ("System.Emitter.RateOverTime") addressable. Guards breadth, the runtime-only
		# exclusions, and that a nested field inherits its serializer clamp.
		# NOTE: this file existed but was never listed here, so none of it ran.
		MCP/McpFieldRegistryTest.cpp
		# Consented MCP WRITE tool: olo_reload_script (#306 item C) — reload the C#
		# script assembly. Same dispatch seam (session write gate + inputSchema
		# enforcement at McpServer.cpp) and shared shaping (MCP/McpReloadScript.h:
		# schema + McpScriptReloadResult->JSON). The reload ACTION is a context hook
		# (ScriptEngine/Mono in the editor), so the test injects a fake hook and never
		# touches Mono. Header-only on the editor side, so no extra editor TU.
		MCP/McpReloadScriptTest.cpp
		# Issue #1841: olo_game_state_digest payload (MCP/McpGameStateDigest.h).
		MCP/McpGameStateDigestTest.cpp
		MCP/McpGameCommandsTest.cpp
		# Consented MCP WRITE tool: olo_renderer_settings_set (#306 item C) — set a
		# multi-valued, session-global renderer / post-process setting (FSR1 upscale
		# mode, tone-map operator, rendering path). Same dispatch seam (session write
		# gate + inputSchema enforcement at McpServer.cpp) and shared core
		# (MCP/McpRendererSettings.h: schema + parse + apply against the POD settings
		# structs, restore-prior-value not CommandHistory). Renderer-light header, so
		# no extra editor TU is pulled in.
		MCP/McpRendererSettingsTest.cpp
		# Consented MCP scene-control WRITE tools: olo_scene_open / olo_scene_play /
		# olo_scene_stop (#316 Part 5) — the scriptable scene switch + play-mode toggle.
		# Same dispatch seam (session write gate + inputSchema enforcement at
		# McpServer.cpp) and shared shaping/validation (MCP/McpSceneControl.h: schemas,
		# ValidateScenePath, result->JSON). The scene ACTIONS are context hooks (the
		# EnTT registry / runtime in the editor), so the test injects fakes and never
		# touches a scene. Header-only on the editor side, so no extra editor TU.
		MCP/McpSceneControlTest.cpp
		# Shared schema/parser/result contract for olo_reflection_probe_bake.
		MCP/McpReflectionProbeBakeTest.cpp
		# Pure request/status/result contract for async or blocking lightmap bakes.
		MCP/McpLightmapBakeTest.cpp
		# Editor panel visibility and clean viewport-overlay controls (#607).
		MCP/McpEditorPanelsTest.cpp
		MCP/McpAssetOpenTest.cpp
		MCP/McpAssetPackBuildTest.cpp
		MCP/McpEditorDebugDrawTest.cpp
		# Consented MCP WRITE tool: olo_editor_select_entity (#607) — select/clear
		# the Scene Hierarchy panel's selection so the Properties inspector draws a
		# given entity's components (unblocks screenshot verification of the whole
		# DrawComponent<T> surface; olo_input_inject can't reliably land a Scene
		# Hierarchy row click). Same dispatch seam (session write gate + inputSchema
		# enforcement at McpServer.cpp) and shared shaping/validation
		# (MCP/McpSelectEntity.h: schema, entity-XOR-clear ParseArgs, result->JSON).
		# The selection ACTION is a context hook (SceneHierarchyPanel in the
		# editor), so the test injects a fake and never opens a window. Header-only
		# on the editor side, so no extra editor TU is pulled in.
		MCP/McpSelectEntityTest.cpp
		# The extraction itself (issue #1123): a command invoked with no MCP
		# server constructed, and every registry command reachable through the
		# adapter with the schema it declared. Pulls in the automation TUs above
		# plus the real command surface (McpTools*.cpp, already listed).
		MCP/McpAutomationRegistryTest.cpp
		# Lua Binding Tests
		Lua/LuaBindingTest.cpp
		# Steamworks platform integration (#644). All five run on EVERY configuration:
		# the manager/binding/routing tests drive a fake backend and need no Steam client
		# at all, and the stub-SDK ON-path test SKIPs cleanly unless the build was
		# configured with -DOLO_WITH_STEAM_STUB_SDK=ON.
		Platform/Steam/SteamManagerTest.cpp
		Platform/Steam/SteamScriptBindingCoverageTest.cpp
		Platform/Steam/SteamStubOnPathTest.cpp
		Platform/Steam/SteamCloudSaveMirrorTest.cpp
		Platform/Steam/SteamInputRoutingTest.cpp
		# Functional / cross-subsystem world-tick tests (see ADR 0001).
		Functional/FunctionalTest.cpp
		Functional/UI/UINavigationTest.cpp
		Functional/UI/ScriptInputTickTest.cpp
		Functional/Cinematic/CinematicDrivesEntitiesTest.cpp
		Functional/Cinematic/CinematicAssetPlaybackTest.cpp
		Functional/AnimationPhysics/FreeFallLandingTest.cpp
		Functional/Physics/TilemapCollidersStopABodyTest.cpp
		Functional/AnimationPhysics/TerrainCollisionTest.cpp
		Functional/AnimationPhysics/TerrainStreamingSculptCollisionTest.cpp
		Functional/AnimationPhysics/ClothSimulationTest.cpp
		Functional/AnimationPhysics/ClothSkeletonAttachTest.cpp
		Functional/AnimationPhysics/ColliderOffsetKeepsEntityOriginTest.cpp
		Functional/AnimationPhysics/PhysicsJoint3DTest.cpp
		Functional/AnimationPhysics/PhysicsJointCollideConnectedTest.cpp
		Functional/AnimationPhysics/VehicleTest.cpp
		Functional/AnimationPhysics/VehicleDifferentialTest.cpp
		Functional/AnimationPhysics/BoatTest.cpp
		Functional/AnimationPhysics/BoatWakeTrailHistoryTest.cpp
		Functional/AnimationPhysics/SailTest.cpp
		Functional/AnimationPhysics/AircraftTest.cpp
		Functional/AnimationPhysics/RagdollTest.cpp
		Functional/AnimationPhysics/WaterBuoyancyTest.cpp
		Functional/AnimationPhysics/WaterWakeBuoyancyTest.cpp
		Functional/AnimationPhysics/FluidCouplingTest.cpp
		Functional/AnimationPhysics/AnimationKeepsTickingUnderPhysicsLoadTest.cpp
		Functional/SaveGame/SceneRoundTripAfterTickTest.cpp
		Functional/SaveGame/CrowdRestoreTest.cpp
		Functional/Networking/PhysicsTransformReplicationTest.cpp
		Functional/Networking/ServerAuthoritativeLoopTest.cpp
		Functional/Networking/InterpolatedComponentsSmoothOnRemoteClientTest.cpp
		Functional/Scene/ScenePauseFreezesAllSubsystemsTest.cpp
		Functional/Scene/GroomWetnessInSimulateTest.cpp
		Functional/AnimationPhysics/EntityDestroyedMidTickTest.cpp
		Functional/AnimationPhysics/PhysicsLayerFilteringTest.cpp
		Functional/AnimationPhysics/EntityAddedAtRuntimeTest.cpp
		Functional/Scene/PhysicsRestartIsCleanTest.cpp
		Functional/Scene/WorldOriginRebasePhysicsTest.cpp
		Functional/Scene/WorldOriginRebaseInstancedTest.cpp
		Functional/Scene/MultipleScenesCoexistTest.cpp
		Functional/Scene/RuntimeSceneSwitchTest.cpp
		Functional/Scene/HierarchyChildFollowsPhysicsParentTest.cpp
		Functional/Scene/WorldTransformPropagationTest.cpp
		Functional/Scene/BoneAttachmentFollowsBoneTest.cpp
		Functional/AI/BehaviorTreeAdvancesViaSceneTickTest.cpp
		Functional/AI/GoapAgentPlansViaSceneTickTest.cpp
		Functional/AI/GoapAuthoredFromLuaViaSceneTickTest.cpp
		Functional/AI/PerceptionDetectsTargetViaSceneTickTest.cpp
		Functional/AI/PerceptionLineOfSightBlockedByWallViaSceneTickTest.cpp
		Functional/Particles/ParticleSystemEmitsAndExpiresTest.cpp
		Functional/Particles/ParticleSystemDeterminismTest.cpp
		Functional/AnimationPhysics/CharacterControllerWalksTest.cpp
		Functional/AnimationPhysics/AnimationBlendCompletesViaSceneTickTest.cpp
		Functional/AnimationPhysics/SpringBoneJiggleViaSceneTickTest.cpp
		Functional/AnimationPhysics/NoiseAnimatorViaSceneTickTest.cpp
		Functional/Networking/SnapshotApplyAcrossScenesTest.cpp
		Functional/AnimationPhysics/Physics2DSimulatesViaSceneTickTest.cpp
		Functional/AnimationPhysics/CharacterControllerContactCallbackTest.cpp
		Functional/AnimationPhysics/ComponentRemovedAtRuntimeTest.cpp
		Functional/AnimationPhysics/TriggerVolumeFiresOverlapEventTest.cpp
		Functional/Scene/SceneStepAdvancesOneFrameTest.cpp
		Functional/Scene/DeterministicReplayProducesSameStateTest.cpp
		Functional/Scene/FixedTimestepDeterminismTest.cpp
		Functional/Scene/RenderInterpolationSmoothsMotionTest.cpp
		Functional/Scene/PrimaryCameraResolutionTest.cpp
		Functional/Scene/ParentedCameraFollowsItsParentTest.cpp
		Functional/Scene/EntityCreateWithUUIDTest.cpp
		Functional/AnimationPhysics/AnimationContinuesAfterPauseResumeTest.cpp
		Functional/AnimationPhysics/SkeletalDeformationHistoryTest.cpp
		Functional/AnimationPhysics/MorphDeformationHistoryTest.cpp
		Functional/AnimationPhysics/AnimatedSurfaceLODTest.cpp
		Functional/AnimationPhysics/CharacterPushesDynamicBodyTest.cpp
		Functional/SaveGame/Save2DBodyVelocityRoundTripTest.cpp
		Functional/AnimationPhysics/TriggerEndEventFiresOnSeparationTest.cpp
		Functional/GameModule/GameCommandPointTest.cpp
		Functional/Gameplay/InventoryAutoPickupOnProximityTest.cpp
		Functional/Gameplay/InventoryEventsEmittedTest.cpp
		Functional/Gameplay/QuestEventsEmittedTest.cpp
		Functional/Scene/EntitySetParentCycleRejectionTest.cpp
		Functional/Scene/DuplicateTagFindableTest.cpp
		Functional/SaveGame/NetworkIdentitySurvivesSaveLoadTest.cpp
		Functional/SaveGame/DialogueUIRebuiltOnContinueTest.cpp
		Functional/SaveGame/RegisteredComponentsSurviveSaveLoadTest.cpp
		Functional/AnimationPhysics/CharacterControllerJumpsTest.cpp
		Functional/Scripting/LuaScriptMutatesTransformViaSceneTickTest.cpp
		Functional/Scripting/LuaScriptOnDestroyFiresTest.cpp
		Functional/AnimationPhysics/RigidbodyDisableGravityFlagTest.cpp
		Functional/AnimationPhysics/InitialLinearVelocityIsAppliedTest.cpp
		Functional/Audio/AudioListenerPositionUpdatesViaSceneTickTest.cpp
		Functional/AnimationPhysics/AnimationGraphStateMachineTickTest.cpp
		Functional/AnimationPhysics/LiveRetargetingTest.cpp
		Functional/AnimationPhysics/LocomotionControllerTest.cpp
		Functional/AnimationPhysics/HumanoidLocomotionWalkTest.cpp
		Functional/AnimationPhysics/MorphTargetGraphAnimationTest.cpp
		Functional/Navigation/NavAgentReachesTargetTest.cpp
		Functional/Asset/AssetHotReloadDoesNotDeadlockTest.cpp
		Functional/Asset/AssetManagerImportsStagedAssetTest.cpp
		Functional/Gameplay/TimedQuestFailsAfterDeadlineTest.cpp
		Functional/Gameplay/AbilityCooldownTicksDownViaSceneTickTest.cpp
		Functional/Atmosphere/ScenePresentationOverrideTest.cpp
		Functional/Atmosphere/WeatherTimeOfDayDirectorTest.cpp
		Functional/Atmosphere/DriftLegWeatherAndSeaStateTest.cpp
		Functional/Scripting/LuaScriptSetsRigidbody2DVelocityTest.cpp
		Functional/SaveGame/AbilityComponentRoundTripTest.cpp
		Functional/SaveGame/TilemapPersistenceRoundTripTest.cpp
		Functional/Dialogue/DialogueTextRevealsOverTicksTest.cpp
		Functional/Gameplay/DamageKillsEntityAndFlipsDeathTagTest.cpp
		Functional/Gameplay/WeaponImpactUsesGameplayDamageTest.cpp
		Functional/Gameplay/DestructibleDebrisTest.cpp
		Functional/Gameplay/StructuralCollapseTest.cpp
		Functional/Gameplay/QuestObjectiveCompletionAdvancesStageTest.cpp
		Functional/Gameplay/PeriodicDamageEffectTicksHealthDownTest.cpp
		Functional/AI/StateMachineTransitionsViaSceneTickTest.cpp
		Functional/Scripting/LuaSetsAbilityAttributeViaSceneTickTest.cpp
		Functional/Scripting/LuaDrivesTerrainRegenerationTest.cpp
		Functional/SaveGame/QuestJournalSceneYAMLRoundTripTest.cpp
		Functional/Gameplay/GameplayEffectExpiresAndRevertsAttributeTest.cpp
		Functional/Gameplay/AbilityBlockedByOwnerTagTest.cpp
		Functional/Gameplay/InventoryStackConsolidationTest.cpp
		Functional/Navigation/NavMeshQueryFindPathBetweenPointsTest.cpp
		Functional/Navigation/NavMeshOffMeshLinkBridgesGapTest.cpp
		Functional/Navigation/NavAgentUnreachableTargetTerminatesTest.cpp
		Functional/Navigation/NavMeshGeneratorBoundsValidationTest.cpp
		Functional/Navigation/CrowdAvoidancePreventsOverlapTest.cpp
		Functional/Navigation/WorldOriginRebaseNavTest.cpp
		Functional/Scripting/LuaRaycastHitsPhysicsBodyTest.cpp
		Functional/Scripting/ScriptPhysics3DPlaySurfaceTest.cpp
		Functional/Scripting/LuaScreenRayFollowsAParentedCameraTest.cpp
		Functional/Scripting/ScriptWritesReachTheJoltBodyTest.cpp
		Functional/AI/NavMeshBakeSkipsMovingGeometryTest.cpp
		Functional/AnimationPhysics/IKTargetEntityResolvesToItsWorldPositionTest.cpp
		Functional/Scripting/LuaCompletesQuestViaIncrementObjectiveTest.cpp
		Functional/Dialogue/DialogueAdvanceMovesToNextNodeTest.cpp
		Functional/Dialogue/DialogueAdvanceGuardsRemovedComponentTest.cpp
		Functional/Gameplay/InventoryTransferItemBetweenContainersTest.cpp
		Functional/Gameplay/InventoryShopTradingTest.cpp
		Functional/Gameplay/ChanneledAbilityAutoDeactivatesAtEndOfDurationTest.cpp
		Functional/Gameplay/MultiStageQuestAdvancesThroughStagesTest.cpp
		Functional/AnimationPhysics/AnimationGraphMultipleEntitiesAdvanceIndependentlyTest.cpp
		Functional/Gameplay/ToggledAbilityReactivateCancelsTest.cpp
		Functional/Gameplay/PeriodicEffectStackingScalesDamageTest.cpp
		Functional/Gameplay/AbilityActivationEffectAppliesToCasterTest.cpp
		Functional/Gameplay/AbilityRequiredTagGatesActivationTest.cpp
		Functional/AnimationPhysics/TwoCharacterControllersCoexistTest.cpp
		Functional/AnimationPhysics/ContactConstraintLimitsHonouredTest.cpp
		Functional/Gameplay/AbilityResourceCostDeductedFromManaTest.cpp
		Functional/Dialogue/DialogueSelectChoiceBranchesToTargetTest.cpp
		Functional/Dialogue/DialogueAcceptsQuestAndGatesOnStateTest.cpp
		Functional/AI/BehaviorTreeSequenceShortCircuitsOnFailureTest.cpp
		Functional/AI/PerceptionMatchesBruteForceViaSpatialIndexTest.cpp
		Functional/AI/FlockingViaSceneTickTest.cpp
		Functional/Rendering/AnimalPathFollowsTerrainTest.cpp
		Functional/Rendering/AnimalPopulationViaSceneTickTest.cpp
		Functional/Rendering/MaterialOverridesPatchImportedMaterialsTest.cpp
		Functional/Scripting/LuaReadsTransformOfAnotherEntityTest.cpp
		Functional/SaveGame/InventoryComponentSceneYAMLRoundTripTest.cpp
		Functional/SaveGame/HierarchyPreservedAcrossSaveLoadTest.cpp
		Functional/Scene/EntityNameMapStaysConsistentTest.cpp
		Functional/Diagnostics/EmptyTickReproTest.cpp
		# RPG progression Functional tests (issue #635): the full class/XP/
		# skill-tree acceptance loop over memory-only assets, the kill-XP hook
		# in ApplyDamage, quest-completion reward XP, and the Lua GrantExperience
		# binding driven through real scene ticks.
		Functional/Gameplay/ProgressionFullLoopTest.cpp
		Functional/Gameplay/PlayerRigDrivesCharacterViaSceneTickTest.cpp
		Functional/Gameplay/CameraRigSpringArmViaSceneTickTest.cpp
		Functional/Gameplay/StrategyCameraRigTest.cpp
		Functional/Gameplay/BuildPlacementIdentityTest.cpp
		Functional/Gameplay/KillGrantsExperienceViaDamageTest.cpp
		Functional/Gameplay/QuestRewardGrantsExperienceTest.cpp
		Functional/Scripting/LuaGrantsExperienceViaSceneTickTest.cpp
		# Discovery loop (issue #881): landing-trigger contact -> DiscoveredSetComponent,
		# no double-count on resting/repeated contact, and the save-game round-trip +
		# old-save (pre-dating the component) migration check the issue calls out.
		Functional/Gameplay/DiscoveryLoopLandingAndSaveTest.cpp
		# FramePacer: frame-rate cap sleep/spin math + EMA delta smoothing (#456)
		FramePacerTest.cpp
		# Octahedral foliage impostor atlas mapping (issue #433)
		Rendering/ImpostorOctahedralTest.cpp
		Rendering/PropertyTests/ImpostorBakeEvidenceTest.cpp
		# Animated MeshPrimitives (issue #592): CreateAnimatedCube / CreateMultiBoneAnimatedCube
		# skinning correctness against the MeshSource bone-influence contract.
		Rendering/PropertyTests/AnimatedMeshPrimitivesPropertyTests.cpp
		Rendering/PropertyTests/SkeletalDeformationVisualEvidenceTest.cpp
		Rendering/PropertyTests/SkinnedNormalsVisualEvidenceTest.cpp
		Rendering/PropertyTests/SkierPreviewEvidenceTest.cpp
		# Skinned auto-batching (issue #1031): a same-pose crowd must collapse into
		# one instanced draw and render the same colour AND motion vectors as the
		# one-draw-per-actor path, measured against a same-input control render.
		Rendering/PropertyTests/CrowdCullTest.cpp
		Rendering/PropertyTests/CrowdVisualEvidenceTest.cpp
		Rendering/PropertyTests/RopePlacementTest.cpp
		Rendering/PropertyTests/LiftVisualEvidenceTest.cpp
		Rendering/PropertyTests/SkinnedCrowdBatchingVisualEvidenceTest.cpp
		# Script-driven runtime spawning (issue #643): the deferred entity-command
		# queue driven from Lua through real Scene::OnUpdateRuntime ticks, under
		# both the parallel and the sequential gameplay executor.
		Functional/Scripting/LuaSpawnsAndDestroysEntitiesTest.cpp
		Functional/Scripting/VisualScriptDrivesGameplayTest.cpp

		# Accessibility (issue #458): global settings + text-scale policy +
		# prefs round-trip; the colour-vision math mirrored from
		# PostProcess_ColorBlind.glsl; and the caption overlay driven through
		# real Scene::OnUpdateRuntime ticks.
		Accessibility/AccessibilitySettingsTest.cpp
		Rendering/ColorBlindMathTest.cpp
		Rendering/PropertyTests/ColorBlindVisualEvidenceTest.cpp
		Rendering/PropertyTests/UIDataVisualEvidenceTest.cpp
		Rendering/PropertyTests/UITextScaleVisualEvidenceTest.cpp
		Rendering/PropertyTests/UIShapesEvidenceTest.cpp
		Rendering/PropertyTests/UIUploadCostTest.cpp
		Rendering/PropertyTests/UIImageEvidenceTest.cpp
		Functional/Accessibility/SubtitlesFollowDialogueStateTest.cpp

		# HDR display output (#1353): the transfer/gamut/EETF contract, the diagnosed
		# mode selection and the display.yaml lifecycle; the scene-to-display chain
		# and the HDR10/scRGB present path on both backends.
		Rendering/DisplayOutputContractTest.cpp
		Rendering/PropertyTests/DisplayOutputEvidenceTest.cpp
)

# The editor's heavy TUs are bound on OloEditorCore now (#1314) — this target links
# that library instead of recompiling its sources, so there is nothing here to pool.
# Called on every tree: without the pool it only records the manifest that
# OLO_HEAVY_COMPILE_SEMAPHORE bounds the same TUs with (#1473).
olo_bind_heavy_compile_pool(OloEngine-Tests "${CMAKE_CURRENT_SOURCE_DIR}"
	"ComponentRoundTripTest.cpp"
)

target_link_libraries(OloEngine-Tests
	OloHeaderToolClassifier
	OloEngine
	# The editor's headless automation/MCP core, linked rather than recompiled (#1314).
	# It carries its own include directories and httplib, so neither is restated here.
	OloEditorCore
	GTest::gtest
	httplib::httplib)

# A Release test binary with a program PDB (#1259), as olo_set_link_options gives
# the apps: the GL capture host is the timing host for Release benchmarks, and a
# crash or a profile in it was unreadable without symbols. Objects already carry
# /Z7 debug info; this only asks the linker to write it out.
if(MSVC)
	target_link_options(OloEngine-Tests PRIVATE $<$<CONFIG:Release>:/DEBUG>)
endif()

# OpenVDB import (#724) CPU contract-test coverage — same reasoning as the
# editor link in OloEditor/CMakeLists.txt: OloEngine-VolumeCook is linked
# here only, never into OloEngine/OloRuntime/OloServer.
if(OLO_WITH_OPENVDB)
	target_link_libraries(OloEngine-Tests OloEngine-VolumeCook)
endif()

# Headless GPU support (docs/ops/self-hosted-gpu-runner.md).
#
# The fixture normally gets its GL 4.6 context from GLFW, which on Linux needs
# an X11 or Wayland display. A headless CI box has neither, so every test gated
# on RenderPropertyFixture::IsGpuAvailable() skips even when a perfectly good
# GPU is sitting there. Linking libEGL lets the fixture fall back to EGL's
# surfaceless platform and talk to the DRM render node directly.
#
# Strictly optional: where libEGL is absent we keep the GLFW-only path and
# those tests skip exactly as they did before, so this cannot break a build.
if(UNIX AND NOT APPLE)
	find_library(OLO_EGL_LIBRARY NAMES EGL)
	find_path(OLO_EGL_INCLUDE_DIR NAMES EGL/egl.h)
	if(OLO_EGL_LIBRARY AND OLO_EGL_INCLUDE_DIR)
		# Plain signature to match the target_link_libraries call above — CMake
		# rejects mixing the plain and keyword forms on a single target.
		target_link_libraries(OloEngine-Tests ${OLO_EGL_LIBRARY})
		target_include_directories(OloEngine-Tests PRIVATE ${OLO_EGL_INCLUDE_DIR})
		target_compile_definitions(OloEngine-Tests PRIVATE OLO_TESTS_HAVE_EGL=1)
		message(STATUS "OloEngine-Tests: headless EGL context path enabled (${OLO_EGL_LIBRARY})")
	else()
		message(STATUS "OloEngine-Tests: libEGL not found - headless GPU tests will skip")
	endif()
endif()

# Copy FFmpeg DLLs next to the test exe so OLO_VIDEO_FFMPEG decode tests can run.
olo_copy_ffmpeg_runtime(OloEngine-Tests)

# Stage steam_api64.dll next to the test exe (#644). Required for the same reason as OloServer:
# OloEngine links the SDK's IMPORT library, so the test binary carries a static import that
# Windows resolves at process load — without the DLL the whole suite fails to start, long before
# any Steam test would have skipped. No-op unless OLO_WITH_STEAM is on with the real SDK.
olo_copy_steam_runtime(OloEngine-Tests)
olo_copy_aftermath_runtime(OloEngine-Tests)

# UsdStageImportTest opens a real stage (#1575). It needs OLO_WITH_USD, which reaches only the TUs
# that test it (#1386, see OloEngine/CMakeLists.txt), so it skips the precompiled header for the
# same reason those do. UsdStage::Open needs USD's plugInfo tree next to the binary, staged the way
# OloEditor/src/CMakeLists.txt stages it for the editor.
#
# The tree's path is read at generate time from the OloEngine target, not from OLO_USD_PLUGIN_TREE:
# OloEngine/CMakeLists.txt adds this directory near its top and resolves USD hundreds of lines
# later, so on a fresh configure that variable was still empty here and the test was silently
# compiled out (issue #828's ordering fault, a third time). A second configure read it from the cache.
# GENEX_EVAL because the path holds its own $<CONFIG> choice, which a custom property does not evaluate.
if(OLO_WITH_USD)
	set_property(SOURCE UsdStageImportTest.cpp APPEND PROPERTY COMPILE_DEFINITIONS OLO_WITH_USD=1)
	set_property(SOURCE UsdStageImportTest.cpp PROPERTY SKIP_PRECOMPILE_HEADERS ON)
	add_custom_command(TARGET OloEngine-Tests POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_directory "$<GENEX_EVAL:$<TARGET_PROPERTY:OloEngine,OLO_USD_PLUGIN_TREE>>" "$<TARGET_FILE_DIR:OloEngine-Tests>/usd"
		COMMENT "Staging USD plugInfo tree next to OloEngine-Tests")
endif()

target_compile_definitions(OloEngine-Tests PRIVATE SOL_ALL_SAFETIES_ON=1)

# Tests do not inherit the engine's private OLO_DEBUG macro. These policy
# assertions describe the actual host configuration, including the Debug editor.
set_property(SOURCE Core/MonoDebuggerPolicyTest.cpp AppLaunchSmokeTest.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS OLO_TEST_HOST_DEBUG=$<IF:$<CONFIG:Debug>,1,0>)
# Nor its OLO_DIST: a Dist engine has no assert box, so Log.h must not declare one here.
set_property(SOURCE CrashDialogGuard.cpp CrashDialogGuardTest.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS $<$<CONFIG:Dist>:OLO_DIST>)
# The precompiled header has Log.h in it already, without that definition.
set_property(SOURCE CrashDialogGuard.cpp CrashDialogGuardTest.cpp PROPERTY SKIP_PRECOMPILE_HEADERS ON)

# The container benchmark (issue #2162) also counts allocations made through
# operator new when this is ON. That replaces the global operator new in the test
# binary, so it is for a benchmark tree only.
option(OLO_TESTS_COUNT_OPERATOR_NEW "Count operator new allocations in AssociativeWorkloadBenchmark" OFF)
if(OLO_TESTS_COUNT_OPERATOR_NEW)
    set_property(SOURCE Containers/AssociativeWorkloadBenchmark.cpp APPEND PROPERTY
        COMPILE_DEFINITIONS OLO_TESTS_COUNT_OPERATOR_NEW=1)
endif()

# The absolute paths tests need, for TestPaths.cpp ALONE. They name this worktree,
# and a definition on the target is part of every test TU's compiler-cache key: with
# seven of them there, no test object came from another worktree as a direct hit, and
# the 139 TUs that used one were compiled again in every worktree (#1574). The root
# CMakeLists.txt adds the shipped programs' paths and then checks that no target
# definition names the worktree. $<PATH:CMAKE_PATH,...> keeps a path a valid C
# string literal on Windows.
#
# EDITOR_ROOT: tests don't depend on the binary's working directory (ADR 0003).
#
# SELF_EXE: for the one test that has to observe the suite from the outside.
# GpuGateSwitchTest re-launches OloEngine-Tests with --olo-gl-backend=none /
# --olo-require-gpu and reads what the child reported, because the GPU gate's "skip
# vs fail" decision is process-wide and cannot be flipped from inside the process
# that already parsed its flags.
#
# HEADERTOOL_EXE: OloHeaderToolModuleModeTest runs the tool's module mode (issue
# #1731) on fixture trees and reads what the tool wrote and what it refused, which
# only a second process can show.
set_property(SOURCE TestPaths.cpp APPEND PROPERTY COMPILE_DEFINITIONS
    "OLO_TEST_PATH_EDITOR_ROOT=\"${CMAKE_SOURCE_DIR}/OloEditor\""
    "OLO_TEST_PATH_SELF_EXE=\"$<PATH:CMAKE_PATH,$<TARGET_FILE:OloEngine-Tests>>\""
    "OLO_TEST_PATH_HEADERTOOL_EXE=\"$<PATH:CMAKE_PATH,$<TARGET_FILE:OloHeaderTool>>\"")

# The build edge already exists through OloEngine -> GenerateBindings ->
# OloHeaderTool; it is stated here because OloHeaderToolModuleModeTest needs the
# BINARY, and must keep getting it if that chain is ever rearranged.
add_dependencies(OloEngine-Tests OloHeaderTool)

# Fix UTF-8 compilation issue
if(MSVC)
	target_compile_options(OloEngine-Tests PRIVATE /utf-8 /FS /bigobj)
endif()

# Tests do not go through olo_set_compiler_options, so repeat its #1501 rule
# here: calling a [[deprecated]] declaration is an error, in tests too.
# _CRT_SECURE_NO_WARNINGS matches the engine targets: getenv / strerror / sscanf
# are standard C, not engine shims, and MSVC's "unsafe" advisory is not what the
# rule is for.
target_compile_definitions(OloEngine-Tests PRIVATE _CRT_SECURE_NO_WARNINGS)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR NOT MSVC)
	target_compile_options(OloEngine-Tests PRIVATE -Werror=deprecated-declarations)
else()
	target_compile_options(OloEngine-Tests PRIVATE /we4996)
endif()

# atomic_queue and spdlog now arrive as vcpkg IMPORTED targets propagated by
# OloEngine's PUBLIC link interface (issue #773) — no explicit include dir needed.
target_include_directories(OloEngine-Tests PRIVATE
	${CMAKE_SOURCE_DIR}/OloEngine/src
	${CMAKE_CURRENT_SOURCE_DIR}
	${CMAKE_CURRENT_SOURCE_DIR}/Rendering
	${CMAKE_SOURCE_DIR}/OloEditor/src/Panels/ContentBrowser
	# MCP dispatch test includes the editor's MCP headers as "MCP/McpServer.h".
	${CMAKE_SOURCE_DIR}/OloEditor/src
	# oloctl sources include each other as "OloCtl/...".
	${OLOCTL_INCLUDE_DIR}
)

# Register tests with CTest so `ctest` discovers them. The WORKING_DIRECTORY
# keeps repo-relative paths (shaders, assets) resolvable — many tests call
# Shader::Create("assets/shaders/...") which only works when CWD is OloEditor.
#
# DISCOVERY_TIMEOUT: the default of 5s is too tight for ASan-instrumented
# Release builds on CI runners — the sanitizer-wrapped startup + DLL load
# path can push `--gtest_list_tests` past 5s, causing the build itself to
# fail with "Process terminated due to timeout" before any test ever runs.
# 120s is very generous under normal conditions but gives sanitizer builds
# ample headroom without masking a genuinely hung binary.
include(GoogleTest)

# Parallel-safety: CI runs the suite with `ctest --parallel`, and because
# gtest_discover_tests registers every gtest case as its own ctest entry, each
# case runs in its own OloEngine-Tests.exe process — different cases of the same
# fixture run concurrently. Every test scratch path comes from
# OloEngine::Tests::TempDir() / TempFile() (TestTempDir.h), which roots them in a
# directory this process claimed exclusively and keys the leaf by gtest case; the
# `test-temp-dir-isolated` pre-commit hook fails any direct temp_directory_path()
# call, so the property is enforced rather than asserted (issue #789 — the earlier
# wording here, "most tests are process-isolated already", had never been
# measured). See the "Parallel-safety contract" section in
# docs/agent-rules/testing-architecture.md.
#
# The one resource that is NOT process-isolated is the engine's SHARED,
# repo-relative mesh cache (OloEditor/assets/cache/mesh/, content-hash keyed).
# These cases each load assets/backpack/backpack.obj and call
# MeshCache::InvalidateCache on it, so under `--parallel` one case's invalidate
# deletes another's just-written cache mid-test (observed:
# ModelLoadDeterminism.Backpack_FreshVsCache failing IsMeshCacheValid). The cache
# path is the engine's real on-disk location, not a test-controlled temp dir, so
# we serialize these offenders against EACH OTHER with a shared RESOURCE_LOCK;
# they still overlap freely with every unrelated test. Keep this list in sync if
# a new test loads + invalidates a shared model cache.
#
# DeccerCubesLoaderFixture joins the list for the same reason (issue #791): its
# SurvivesAWarmMeshCacheRoundTrip case invalidates a variant's .omesh, writes it
# cold, then reads it warm. LoadsWithMeshesAndFiniteBounds loads the SAME source
# files, so under --parallel the two cases race over one cache entry — the
# round-trip's invalidate can land between the other case's write and read. Both
# cases are matched with one wildcard.
#
# The renderer state-machine device suites (#1349) invalidate nothing, but every
# case cold-loads the same generated 40-mesh model and so writes the same .omesh
# entry on its first run; serialising them keeps two first runs from writing it
# at once. They are GPU-bound and long, so running them one at a time costs
# nothing a GPU box would not already pay.
set(OLO_MESH_CACHE_TESTS
	"RendererStateMachineEvidence.*:RendererStateMachineNegativeControl.*:ModelLoadDeterminism.Backpack_FreshVsCache:DataRoundTripTest.BackpackLegacyObjImportsPbrCompanionMaps:DataRoundTripTest.BackpackLegacyObjFlipsUvsToMatchTextureUploads:AllVariants/DeccerCubesLoaderFixture.*")

# THE HEAVY SET: cases that are either memory-heavy or long, weighted so ctest can
# run the other ~7,800 cases four-wide without four heavy ones ever landing at once.
#
# Measured 2026-09-12 on the self-hosted Linux runners (ASan, ctest --parallel 2,
# run 34686730577): 8,109 cases, 111 min of summed case time for a 56 min step.
# 7,785 of them take under one second -- 83 of those 111 minutes is the engine's
# per-process start-up (0.64 s median here, 0.62 s on the Windows dev box),
# paid once per case because every case is its own process. The 318 cases over a
# second hold the other 28 minutes, and the ones over 10 s are all in the suites
# below. Memory is the same shape: of the 8,205 cases on the Windows dev box, 265
# peak above 1.2 GB committed or 20 s, all in these suites (the visual-evidence
# and GPU-contract families, the path tracer, the fluid solver, the sailing
# model, the benchmarks).
#
# `PROCESSORS 2` makes each of these count double against ctest's --parallel
# budget, so `--parallel 4` runs four light cases or two heavy ones or one heavy
# and two light -- never four heavy -- which keeps the runner inside its 14 GiB
# cgroup while the light majority, whose whole cost is process start-up, gets
# the extra width. `COST 100` makes ctest schedule them first, so the 90 s cases
# do not start last and dangle alone at the end of the step (there is no
# CTestCostData history on a fresh CI tree, and without COST the order is
# discovery order). Over-inclusion here is the safe direction: a light case
# wrongly listed only loses a little parallelism.
#
# The memory ceiling in the test binary (--olo-rss-ceiling-mb, default 6 GiB)
# is the backstop for a case that grows past what this weighting assumes.
#
# THE GROOM COMPARISON FAMILIES ARE HERE FOR A SECOND REASON: the per-suite
# bucket below shares ONE 600 s budget across all of a suite's cases, and these
# suites have single cases that eat most of it. On the ASan + LSan (Linux) run
# of PR #1406 the NINE slowest ctest entries of 2 024 were all groom per-suite
# entries:
#
#   GroomCoverageComparison.*        600.04 s  ***Timeout  (NearSilhouette alone 533.9 s)
#   GroomFibreEnergyTest.*           461.76 s  77% of budget
#   GroomCoverageStability.*         368.32 s  61%
#   GroomCoatShadowComparison.*      289.42 s  48%
#   GroomLodComparisonHumanScalp.*   262.36 s  44%
#   GroomLodComparisonLongCoat.*     196.63 s  33%
#   GroomLodShellTier.*              181.70 s  30%
#   GroomLodComparisonShortCoat.*    135.97 s  23%
#   GroomCoatShadowReference.*        93.41 s  16%
#
# The tenth entry was a PathTracer case at 93 s — which is already listed here,
# so it runs per case against ctest's 1500 s default and 93 s is 6% of ITS
# budget. That contrast is the whole point: the same wall-clock cost is fine
# per case and fatal per suite.
#
# A suite that fits today at 77% is one slower neighbour away from not fitting,
# and which neighbour it gets depends on the shard partition, which moves
# whenever anyone adds a test file. So these do not belong in a shared budget at
# all, and listing them here is the fix rather than raising a timeout.
# *ShippedGroomBinding* (#1674): each body case imports a full rigged model twice and
# decodes its cooked coats -- the Samoyed's pair is ~170 MB -- so under the sanitizers
# one case is a large fraction of a shared suite entry's budget. Per case, it is not.
set(OLO_HEAVY_TESTS
	"*VisualEvidence*:*Evidence*:*VisualTest*:*GpuContract*:*GPUContract*:*Benchmark*:*PerfProbe*:*Perf.*:PathTracer*:ReSTIRDIOracle.*:ReSTIRGIOracle.*:DDGIReferenceParity*:DriftSailingTest.*:SailTest.*:CPUFluidSolver.*:FluidCouplingTest.*:GaussianSplat*:VulkanPassSuite.*:VulkanParallelRecordingDevice.*:AssetSceneLoad.*:RuntimeAssetPackTest.*:ProceduralSkyBake*:StarNestSkyBake*:ModelLoadDeterminism.*:VirtualGeometry*:OceanFFT*:LightmapBleedRoom.*:LightmapInstancedBleedRoom.*:AutoMeshLODScene.*:DeferredOccludedInstanceFieldScene.*:ModelComponentGPUSceneScene.*:ModelFleetScene.*:GPUSceneRasterMigrationScene.*:SubmeshMaterialPathParity.*:ShaderDebugDraw*:TerrainGPUPick*:TerrainGPUQuadtree*:TwoSidedShadowCast.*:McpHeadlessAttachTest.*:SceneRenders3D.*:WorldTransformPropagation*:RenderPathDrift.*:BindlessShaderPipeline.*:GPUScene.*:GPUSceneAntiDuplicationRatchet.*:DebugLevers.*:FunctionalTestFixtureCoverage.*:FlockingViaSceneTickTest.*:ShaderUBOSizeConsistency.*:ShaderReflectionBinding.*:ShaderCrossConsistency.*:GroomCoverageComparison.*:GroomCoverageStability.*:GroomFibreEnergyTest.*:GroomCoatShadowComparison.*:GroomCoatShadowReference.*:GroomLodShellTier.*:GroomLodComparisonHumanScalp.*:GroomLodComparisonLongCoat.*:GroomLodComparisonShortCoat.*:AllRowsAllArms/CrossPathLightingMatrix.*:BsdfSamplingDistribution*:BsdfMutationDetectionTest.*:BsdfIdentityOracleTest.*:*ShippedGroomBinding*:EnginePipelineColdSession*:GroomWorldReleaseTest.*")

# --olo-* flags for every ctest-launched test process (a CMake list, so
# `-DOLO_TESTS_CTEST_ARGS=--olo-gl-backend=none` is one flag and
# `"--olo-gl-backend=egl;--olo-require-gpu"` is two). This is how a CI job that
# drives the suite through ctest, and therefore never writes the test command
# line itself, still states what it tested: the value is in the configure line
# the job log prints, and `ctest -V` shows it on every launched command. An
# environment variable would work too and is deliberately not offered -- see
# TestOptions.h for why the suite's knobs are flags. Empty by default; the
# direct-binary path (the AMD nightly, a developer's shell) is unaffected.
set(OLO_TESTS_CTEST_ARGS "" CACHE STRING
	"Extra --olo-* flags passed to every test process ctest launches (semicolon-separated)")
if(OLO_TESTS_CTEST_ARGS)
	message(STATUS "OloEngine-Tests: ctest will launch every test with: ${OLO_TESTS_CTEST_ARGS}")
endif()

# THE VULKAN SCENE PROCESS (#1556): one more entry, the same binary started with
# --olo-rhi=vulkan, which renders the ported RendererAttachedTest suites on a
# windowless VulkanContext. One process holds one backend, so it cannot be a
# slice of the passes below; those same suites ALSO run there, on GL. The suite
# list is vulkan_scene_filter.txt, which vulkan-software.yml's scene step reads
# as well. On a machine with no satisfying Vulkan device every case skips, as the
# device-gated suites do; --olo-gl-backend=none skips them too. --olo-require-gpu
# demands the GL context this process never makes, so it is not passed on.
if(OLO_WITH_VULKAN)
	file(READ "${CMAKE_CURRENT_SOURCE_DIR}/vulkan_scene_filter.txt" OLO_VK_SCENE_FILTER)
	string(STRIP "${OLO_VK_SCENE_FILTER}" OLO_VK_SCENE_FILTER)
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/vulkan_scene_filter.txt")
	set(_olo_vk_scene_args ${OLO_TESTS_CTEST_ARGS})
	list(FILTER _olo_vk_scene_args EXCLUDE REGEX "^--olo-require-gpu$")
	add_test(NAME OloEngine-Tests_VulkanScene
		COMMAND OloEngine-Tests --olo-rhi=vulkan "--gtest_filter=${OLO_VK_SCENE_FILTER}" ${_olo_vk_scene_args}
		WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/OloEditor)
	set_tests_properties(OloEngine-Tests_VulkanScene PROPERTIES PROCESSORS 2 COST 100 TIMEOUT 3600)

	# THE COLD-SESSION GUARD (#1650, #1669): the same --olo-rhi=vulkan process, for
	# EnginePipelineColdSessionTest alone: a first session with no manifest, on the
	# Sandbox project's own scenes, draws nothing nobody requested. Not in
	# vulkan_scene_filter.txt, because a software ICD compiles every pipeline at its
	# first draw and one path's cold render of the acceptance scene took 26 minutes
	# on lavapipe; its cold-render cases skip on a software device and run on
	# hardware (every local ctest).
	add_test(NAME OloEngine-Tests_VulkanPipelineColdSession
		COMMAND OloEngine-Tests --olo-rhi=vulkan "--gtest_filter=EnginePipelineColdSessionTest.*" ${_olo_vk_scene_args}
		WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/OloEditor)
	set_tests_properties(OloEngine-Tests_VulkanPipelineColdSession PROPERTIES PROCESSORS 2 COST 100 TIMEOUT 3600
		RESOURCE_LOCK "olo_sandbox_registry")

	# PIPELINES FROM PASS DECLARATIONS (#1669): the same --olo-rhi=vulkan process, for
	# the PipelineDeclarationCoverageTest cases that restart the session cold with no
	# manifest (every path under CSM and VSM, every configuration change, and the #1886
	# scene opened with its terrain, water and foliage requested ahead). They
	# skip on a software device for the reason the cold-session guard does: a cold restart
	# drops every created pipeline, and lavapipe compiles each again at its first
	# draw, in this case and in every suite after it. The suite's other cases (the
	# negative control, new content, the #1651 skip gate) restart nothing and are in
	# vulkan_scene_filter.txt.
	add_test(NAME OloEngine-Tests_VulkanPipelineDeclarations
		COMMAND OloEngine-Tests --olo-rhi=vulkan
			"--gtest_filter=AllPaths/PipelineDeclarationColdStart.*:AllChanges/PipelineDeclarationConfigurationChange.*:AllPaths/PipelineSceneOpenedAhead.*"
			${_olo_vk_scene_args}
		WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/OloEditor)
	set_tests_properties(OloEngine-Tests_VulkanPipelineDeclarations PROPERTIES PROCESSORS 2 COST 100 TIMEOUT 1800)

	# THE LIFECYCLE SOAK (#1796): the same --olo-rhi=vulkan process, for LifecycleSoak.*
	# alone. It loads the real Sandbox project (so it shares the registry lock with the
	# GL pass that runs it) and walks every render path and two quality tiers each cycle,
	# so on a software ICD every pipeline of three paths compiles cold at its first draw
	# (see the seed guard above). On hardware, in every local ctest; the long run is
	# scripts/lifecycle-soak.ps1.
	add_test(NAME OloEngine-Tests_VulkanLifecycleSoak
		COMMAND OloEngine-Tests --olo-rhi=vulkan "--gtest_filter=LifecycleSoak.*" ${_olo_vk_scene_args}
		WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/OloEditor)
	set_tests_properties(OloEngine-Tests_VulkanLifecycleSoak PROPERTIES PROCESSORS 2 COST 100 TIMEOUT 3600
		RESOURCE_LOCK "olo_sandbox_registry")

	# EVERY SCENE SUITE AS A FIRST SESSION (#1669): the scene filter again, with
	# OLO_PSO_COLD_PER_TEST=1. Each test starts with no created pipeline and no
	# manifest (PipelineDeclarationCheck) and fails on a never-requested one, so
	# each suite is the cold-start cell of the content it renders. Hardware only,
	# for the seed guard's reason; the listener ignores the variable on a software
	# device, where this entry is then the plain scene filter a second time.
	add_test(NAME OloEngine-Tests_VulkanSceneColdPerTest
		COMMAND OloEngine-Tests --olo-rhi=vulkan "--gtest_filter=${OLO_VK_SCENE_FILTER}" ${_olo_vk_scene_args}
		WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/OloEditor)
	set_tests_properties(OloEngine-Tests_VulkanSceneColdPerTest PROPERTIES PROCESSORS 2 COST 100 TIMEOUT 3600
		ENVIRONMENT "OLO_PSO_COLD_PER_TEST=1")

	# THE HEAVY SCENE SUITES: the same --olo-rhi=vulkan process, for the Drift island
	# and terrain-shadow suites lavapipe cannot afford. Measured on the PR #1761 run,
	# they took ~65 of the lavapipe scene step's 90 minutes (DriftEveryIslandPaths
	# 21 min, TerrainShadowFromChunks 15, DriftIslandPaths 14, TerrainShadowUntessellated
	# 9) and pushed the job into GitHub's 6-hour limit with cases unrun. They stay in
	# the Vulkan process here, on hardware, in every local ctest. The single-view
	# foliage stress case needs 4,320 frames and reached the 150-minute software
	# scene limit after seven of its nine arms on master run 45755461165. The world
	# release suites (#2108, #2130) draw a 400,000-strand coat, and one of their
	# cases needs a ray-tracing device. See
	# docs/agent-rules/vulkan-software-driver-ci.md for the scene budget.
	add_test(NAME OloEngine-Tests_VulkanSceneHeavy
		COMMAND OloEngine-Tests --olo-rhi=vulkan
			"--gtest_filter=AllPaths/TerrainShadowFromChunks.*:AllPaths/TerrainShadowUntessellated.*:AllPaths/MountainTerrainEvidence.*:AllPaths/ForestEvidence.*:ForestContract.*:AllPaths/DriftIslandPaths.*:AllIslands/DriftEveryIslandPaths.*:AllCells/RendererMemoryAdmissionEvidence.*:RendererMemoryAdmissionTransitions.*:MultiViewFoliage.SingleViewFoliageRepro:GroomWorldReleaseTest.*:TestWorldGpuDrain.*"
			${_olo_vk_scene_args}
		WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/OloEditor)
	set_tests_properties(OloEngine-Tests_VulkanSceneHeavy PROPERTIES PROCESSORS 2 COST 100 TIMEOUT 3600)
endif()

# gtest_discover_tests forwards the binary's stderr. MSBuild treats Tracy's
# intermittent "ERROR: SymInitialize FAILED" as a failed post-build command
# even when the listing exits 0 (#2046). Let CTest discover the three per-case
# sets on Visual Studio. OloSuiteDiscovery captures stderr itself, so the
# remaining light suites can still be discovered at link time.
if(CMAKE_GENERATOR MATCHES "^Visual Studio" AND NOT DEFINED CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE)
	set(CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE PRE_TEST)
endif()

# Discovery runs after every link of this target, so its cost is part of every test build.
# CMake asks gtest for a JSON listing, which names all ~2,000 suites whatever the filter is,
# and its parser reads the whole document again for each value: the three calls below took
# 35-65 s per link for 1,602 cases, and the binary itself needs about 1 s a call. An empty
# --gtest_output, after CMake's own, leaves no JSON file and selects its text parser: 4-5 s,
# the same tests and properties, minus the source line an IDE would jump to (#1574).
set(OLO_TESTS_DISCOVERY_ARGS "")
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.31) # DISCOVERY_EXTRA_ARGS is new in 3.31
	set(OLO_TESTS_DISCOVERY_ARGS DISCOVERY_EXTRA_ARGS "--gtest_output=")
endif()

# The mesh-cache, Sandbox registry and heavy filters are disjoint. The suite
# pass below excludes all three so every case lands in exactly one pass.
gtest_discover_tests(OloEngine-Tests
	WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/OloEditor
	DISCOVERY_TIMEOUT 120
	TEST_FILTER "${OLO_MESH_CACHE_TESTS}"
	EXTRA_ARGS ${OLO_TESTS_CTEST_ARGS}
	${OLO_TESTS_DISCOVERY_ARGS}
	PROPERTIES RESOURCE_LOCK "olo_mesh_cache" PROCESSORS 2 COST 100
)
# The fixtures that load the real Sandbox project and put its tracked
# AssetRegistry.oar back afterwards (ScopedFileRestore): each snapshots the file
# before its EditorAssetManager rewrites it, so two of them at once can each
# restore the other's rewrite. One lock serialises them, with
# OloEngine-Tests_VulkanPipelineColdSession above.
set(OLO_SANDBOX_REGISTRY_TESTS "AcceptanceSceneTest.*:LifecycleSoak.*")
gtest_discover_tests(OloEngine-Tests
	WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/OloEditor
	DISCOVERY_TIMEOUT 120
	TEST_FILTER "${OLO_SANDBOX_REGISTRY_TESTS}-${OLO_MESH_CACHE_TESTS}:${OLO_HEAVY_TESTS}"
	EXTRA_ARGS ${OLO_TESTS_CTEST_ARGS}
	${OLO_TESTS_DISCOVERY_ARGS}
	PROPERTIES RESOURCE_LOCK "olo_sandbox_registry" PROCESSORS 2 COST 100
)
gtest_discover_tests(OloEngine-Tests
	WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/OloEditor
	DISCOVERY_TIMEOUT 120
	TEST_FILTER "${OLO_HEAVY_TESTS}-${OLO_MESH_CACHE_TESTS}"
	EXTRA_ARGS ${OLO_TESTS_CTEST_ARGS}
	${OLO_TESTS_DISCOVERY_ARGS}
	PROPERTIES PROCESSORS 2 COST 100
)
# The light majority, one ctest entry per SUITE. Wired the way gtest_discover_tests
# wires POST_BUILD discovery: a -P script runs after every link of the target and
# rewrites a per-config tests file, which a small include file pulls into ctest
# through the directory's TEST_INCLUDE_FILES. The include file is generated at
# configure time; the tests file only exists after a build, and until then ctest
# sees one NOT_BUILT placeholder instead of silently nothing.
set(_olo_suite_base "${CMAKE_CURRENT_BINARY_DIR}/OloEngine-Tests_suites")
get_property(_olo_is_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(_olo_is_multi_config)
	string(APPEND _olo_suite_base "_$<CONFIG>")
endif()
set(_olo_suite_tests_file "${_olo_suite_base}_tests.cmake")
set(_olo_suite_include_file "${_olo_suite_base}_include.cmake")
add_custom_command(
	TARGET OloEngine-Tests POST_BUILD
	BYPRODUCTS "${_olo_suite_tests_file}"
	COMMAND "${CMAKE_COMMAND}"
		"-DTEST_EXECUTABLE=$<TARGET_FILE:OloEngine-Tests>"
		"-DTEST_WORKING_DIR=${CMAKE_SOURCE_DIR}/OloEditor"
		"-DTEST_EXTRA_ARGS=${OLO_TESTS_CTEST_ARGS}"
		"-DTEST_EXCLUDE_FILTER=${OLO_MESH_CACHE_TESTS}:${OLO_HEAVY_TESTS}:${OLO_SANDBOX_REGISTRY_TESTS}"
		"-DCTEST_FILE=${_olo_suite_tests_file}"
		-DTEST_DISCOVERY_TIMEOUT=120
		-DCHUNK_SIZE=40
		-DDEFAULT_TIMEOUT=1800
		-P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/OloSuiteDiscovery.cmake"
	VERBATIM
)
# A POST_BUILD command only re-runs when the target relinks, so an edit to the
# discovery script alone would leave a stale tests file behind; making the script
# a link dependency forces the relink, and with it the re-discovery.
set_property(TARGET OloEngine-Tests APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/OloSuiteDiscovery.cmake")
file(GENERATE OUTPUT "${_olo_suite_include_file}" CONTENT
"if(EXISTS \"${_olo_suite_tests_file}\")
  include(\"${_olo_suite_tests_file}\")
else()
  add_test(OloEngine-Tests_suites_NOT_BUILT OloEngine-Tests_suites_NOT_BUILT)
endif()
")
if(_olo_is_multi_config)
	# TEST_INCLUDE_FILES takes no generator expressions: point it at a fixed file
	# that forwards to the per-config one ctest is running, exactly as the
	# GoogleTest module does for its own discovery.
	string(REPLACE [[_$<CONFIG>]] [[_${CTEST_CONFIGURATION_TYPE}]] _olo_suite_include_cfg "${_olo_suite_include_file}")
	string(REPLACE [[_$<CONFIG>]] "" _olo_suite_include_file "${_olo_suite_include_file}")
	file(WRITE "${_olo_suite_include_file}"
"if(EXISTS \"${_olo_suite_include_cfg}\")
  include(\"${_olo_suite_include_cfg}\")
endif()
")
endif()
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${_olo_suite_include_file}")

