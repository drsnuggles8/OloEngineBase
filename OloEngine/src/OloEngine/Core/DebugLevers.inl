// =============================================================================
// THE list of the engine's debug/diagnostic levers. Not a header — a table,
// included several times with different macro definitions (the same trick
// Scene.cpp uses for the generated OnComponent*Noop lists).
//
// Add a lever HERE and nowhere else. The declarations, the definitions, the
// environment seeding and the enumeration used by the startup log and the MCP
// tool are all generated from these lines, so there is no second list to keep
// in sync. That is the whole point: before this file the levers were 21
// independent `Env::IsTruthy(...)` reads with no way to ask what existed.
//
// Six shapes, because the levers genuinely differ and flattening them would
// change behaviour:
//
//   OLO_LEVER_TOGGLE  (Id, "ENV", "help")            Env::IsTruthy — lenient. "1"/"true"/"yes" on.
//   OLO_LEVER_EXACT   (Id, "ENV", "help")            Env::IsExactly "1" — a typo must NOT read as on.
//   OLO_LEVER_TRISTATE(Id, "ENV", "help")            "0"/"false" off, "1"/"true" on, anything else
//                                                    leaves the hardware-derived default alone.
//   OLO_LEVER_INT     (Id, "ENV", min, "help")       below min or unparseable => unset, never 0.
//   OLO_LEVER_NUMBER  (Id, "ENV", min, max, "help")  outside [min,max] or non-finite => unset.
//   OLO_LEVER_TEXT    (Id, "ENV", "help")            a path/string. Read-only: no setter, because
//                                                    every one of these is consumed once at init.
//
// Anything with a runtime setter is settable from code, tests and
// olo_debug_levers_set. TEXT levers deliberately are not.
// =============================================================================

// --- OpenGL shader route ----------------------------------------------------
OLO_LEVER_TRISTATE(GLShadersFromGlsl, "OLO_GL_SHADERS_FROM_GLSL",
                   "Which route an OpenGL program takes to the driver. Unset, each shader's own "
                   "OLO_GL_GLSL_ROUTE token decides: SPIRV-Cross GLSL text through glShaderSource for a shader "
                   "that names it, glShaderBinary SPIR-V for every other. 1 puts every program on the text "
                   "route (narrowed by OLO_GL_SHADERS_FROM_GLSL_MATCH), 0 none. Read as each program is "
                   "created, so set it before launch: the A/B for what the driver's SPIR-V ingestion costs.")
OLO_LEVER_TEXT(GLShadersFromGlslMatch, "OLO_GL_SHADERS_FROM_GLSL_MATCH",
               "With OLO_GL_SHADERS_FROM_GLSL=1, take the GLSL-text route only for shaders whose path contains "
               "one of these comma-separated substrings (e.g. 'Foliage_'), so one shader family can be A/B'd "
               "against the rest of the frame.")

// --- Render graph -----------------------------------------------------------
OLO_LEVER_TOGGLE(RenderGraphDiagnostics, "OLO_RENDERGRAPH_DIAGNOSTICS",
                 "Verbose render-graph build/execute tracing, plus the registration-order-sensitivity diagnostic.")
OLO_LEVER_TOGGLE(PoisonTransients, "OLO_RG_POISON_TRANSIENTS",
                 "Clear every pool-acquired transient to a per-resource hue at materialize time, so a texel "
                 "that reaches a consumer unwritten this frame is unmistakable (poison hue = stale pool "
                 "content; black = something actively wrote black mid-frame).")
OLO_LEVER_TOGGLE(DisableTransientAliasing, "OLO_RG_DISABLE_ALIASING",
                 "Give every transient its own physical backing. If an artifact disappears under this, the "
                 "transient planner's lifetime analysis let two live resources share one GPU object.")
OLO_LEVER_TOGGLE(VerifyDeclarationCache, "OLO_RG_VERIFY_DECLARATION_CACHE",
                 "On every frame whose declaration key matches the cached one, rebuild the blackboard and the "
                 "frame graph anyway and compare the compiled plan with the cached plan (issue #1333). A "
                 "difference is a declaration input missing from FrameGraphDeclarationConfig: it logs the passes "
                 "that differ and counts a stale-cache detection. Costs a full rebuild per frame.")
OLO_LEVER_TOGGLE(BlackSquareHunt, "OLO_RG_BLACKSQUARE_HUNT",
                 "Extra per-pass logging for the transient black-square artifact hunt.")
OLO_LEVER_TOGGLE(RenderGraphCopyLedger, "OLO_RG_COPY_LEDGER",
                 "Record every GPU image copy a render-graph frame issues -- executing pass, source and destination "
                 "graph resources, bytes, and whether the pass declared the destination write -- and log a summary "
                 "every 120 frames (issue #1332). The measurement behind the attachment-export reports.")
OLO_LEVER_EXACT(RenderGraphSequential, "OLO_RENDERGRAPH_SEQUENTIAL",
                "Keep render-graph work in one submission and suppress split-barrier fence scheduling. "
                "The normal per-pass barriers remain, making this the A/B for a queue-scheduling race.")
OLO_LEVER_EXACT(RenderGraphReverseTieBreak, "OLO_RENDERGRAPH_REVERSE_TIE_BREAK",
                "Order passes that no edge orders in REVERSE registration order (#1331). Still a valid topological "
                "order, so a frame that changes under it depended on an undeclared edge: registration order, a "
                "hidden CPU publication or an unnamed out-of-band resource. The A/B for hidden scheduling edges.")
OLO_LEVER_EXACT(DisableGBufferFlagsResolve, "OLO_GBUFFER_NO_FLAGS_RESOLVE",
                "Skip the G-Buffer flags-lane resolve (issue #996), leaving RT2's alpha as the average "
                "blit left it. That is the pre-#996 behaviour, so this is the A/B for the black fringe on "
                "ClosureV2 silhouettes in the resolved-MSAA deferred mode (MSAA > 1, per-sample lighting "
                "off) — turn it ON and the fringe comes back.")

// --- Command packets ----------------------------------------------------------
OLO_LEVER_TRISTATE(CommandLifecycleValidation, "OLO_COMMAND_LIFECYCLE_VALIDATION",
                   "Digest every command packet when its first replay freezes it, and re-check the digest before and "
                   "after every replay (#1335). Catches a write into a frozen packet through a pointer taken during "
                   "preparation, which no accessor check can see. \"1\" on, \"0\" off; unset keeps the build "
                   "default (on in Debug, off in Release).")
OLO_LEVER_EXACT(SerialMeshSubmission, "OLO_RENDERER_SERIAL_MESH_SUBMISSION",
                "Submit every Renderer3D::SubmitMeshesParallel batch on the calling thread through DrawMesh, the branch "
                "a batch under the parallel threshold already takes, instead of DrawMeshParallel on the worker pool "
                "(#1349). The two branches must produce the same packets; this is the A/B that says whether they "
                "do. Read per call, so it applies to the next submitted batch.")

OLO_LEVER_EXACT(RestageModelRecords, "OLO_RENDERER_RESTAGE_MODEL_RECORDS",
                "Resolve and stage every ModelComponent's GPU Scene records and shadow and GI casters from scratch each "
                "frame, instead of keeping them until the entity's transform, model or materials change (#2106). The two "
                "must give the same frame; this is the A/B for a record or caster that should have changed and did not, "
                "and for the Submit3D::ModelRecords time. Read per view frame.")

// --- Grooms -----------------------------------------------------------------
OLO_LEVER_EXACT(GroomNoDepthPrepass, "OLO_GROOM_NO_DEPTH_PREPASS",
                "Draw each groom in ONE pass -- depth LESS with depth writes on, every passing fragment shaded -- "
                "instead of the depth prepass and the shading draw at EQUAL (#1533 E1). The same fragments win "
                "either way, so this is the A/B for whether the prepass pays for its second raster: compare the "
                "GroomPass GPU time with it on and off. Read per frame.")
OLO_LEVER_EXACT(GroomProxyOnCpu, "OLO_GROOM_PROXY_ON_CPU",
                "Build a bound coat's ray-traced proxy on the CPU -- deform the rest stream's segments, convert them "
                "to crossed ribbons and upload the vertices -- instead of in GroomProxyDeformToBuffer.comp (#1533). "
                "The two produce the same ribbons to float rounding (a degenerate segment is dropped on the CPU and "
                "written as a zero-area quad on the GPU); this is the A/B for the GroomProxy CPU scopes and for the "
                "shadow. Read per frame.")
OLO_LEVER_EXACT(GroomGuidesExpandedOnCpu, "OLO_GROOM_GUIDES_EXPANDED_ON_CPU",
                "Expand a simulated coat's guide stand-ins on the CPU and upload every slot's displacement, instead "
                "of sending the simulated guides alone for GroomExpandGuides.comp to expand (#1589). The two draw "
                "the same coat to float rounding; this is the A/B for GroomPass/RootFrames/Upload and the "
                "DeformedUploadBytes the kernel removes. Read per frame.")
OLO_LEVER_NUMBER(GroomShadowCasterFraction, "OLO_GROOM_SHADOW_CASTER_FRACTION", 0.015625f, 1.0f,
                 "Cast every groom's scene shadow from this share of its strands in EVERY view, instead of the share "
                 "each view's width floor allows (GroomShadowCasterFraction, #1533 E1). 1 casts the whole coat -- the "
                 "A/B against the subset, for the shadow pass's GroomCasters time and for the look. Rounded up to a "
                 "sixty-fourth. Unset keeps the per-view rule. Read per frame.")
OLO_LEVER_EXACT(GroomNoCoatMarch, "OLO_GROOM_NO_COAT_MARCH",
                "DIAGNOSTIC SUBSTITUTION (#1533 cost matrix): every groom's coat-volume march answers 'no coat in "
                "the way' -- transmittance 1 -- while the volume is still baked and bound and its dual scattering "
                "still evaluated. NOT the shipped look: the A/B that separates the march's cost from the rest of "
                "the coat's shading (OLO_DOG_COST_SUB=nomarch). Read per frame.")
OLO_LEVER_EXACT(GroomNoCoatBody, "OLO_GROOM_NO_COAT_BODY",
                "Leave the body out of every groom's coat march (#1533): a rest bake still marks the body into its "
                "volume, but the shader counts it for no light, so a light that does not cast, the sky and the VSM "
                "reach the fur through the body as they did before it was there. The A/B for the body's share of "
                "the coat's light (TheLightTheBodyCannotStopIsMeasuredRegionByRegion). Read per frame.")
OLO_LEVER_EXACT(GroomConstantFibre, "OLO_GROOM_CONSTANT_FIBRE",
                "DIAGNOSTIC SUBSTITUTION (#1533 cost matrix): every groom's fibre scattering -- the BCSDF per light "
                "and its ambient response -- replaced by a constant lobe, with every attenuation (scene shadow, coat "
                "march, dual scattering) still evaluated. NOT the shipped look: the A/B that separates the fibre "
                "evaluation's cost from the volume traversal's (OLO_DOG_COST_SUB=nofibre). Read per frame.")

// --- Audio ------------------------------------------------------------------
OLO_LEVER_TOGGLE(AudioSilent, "OLO_AUDIO_SILENT",
                 "Open miniaudio's null device instead of the speakers: everything plays in real time and nothing is "
                 "heard (#1756). Automated runs set it. Read once, when the audio engine starts, so set it before "
                 "launch.")

// --- Fault injection ----------------------------------------------------------
// Deliberately WRONG behaviour, for the negative controls of the renderer
// state-machine harness (#1349): each one re-creates a known class of renderer
// defect so a test can prove the check meant to catch that class does catch it.
// A check that stays green with its fault on is not a check. Exact "1" only, and
// never set these outside a test: every one of them breaks rendering on purpose.
OLO_LEVER_EXACT(FaultStaleDeclarationKey, "OLO_FAULT_STALE_DECLARATION_KEY",
                "FAULT (#1349 negative control): leave every pass's own declaration inputs (PassStates: enables, "
                "readiness, bucket gates) out of the render-graph declaration key, so a pass that starts or stops "
                "declaring work keeps the cached graph. Re-creates the #1315 class of bad cache invalidation.")
OLO_LEVER_EXACT(FaultShareViewCameraHistory, "OLO_FAULT_SHARE_VIEW_CAMERA_HISTORY",
                "FAULT (#1352 negative control): activating a scene view leaves RendererViewState where it is, so "
                "every view reads and writes one camera history (previous view-projection, jitter, the observed "
                "projection, the Hi-Z pyramid's validity) as the renderer did before it had views. Re-creates the "
                "coupling isolated-vs-shared-view exists to catch.")
OLO_LEVER_EXACT(FaultAdvanceWorldEveryView, "OLO_FAULT_ADVANCE_WORLD_EVERY_VIEW",
                "FAULT (#1352 negative control): every view of a physical frame advances the world as its primary "
                "view does: object poses rotate to 'previous', the GPU Scene is extracted and the stochastic index "
                "and the simulation clocks step once per VIEW. Re-creates the frame coupling of a renderer whose "
                "every BeginScene was a frame.")
OLO_LEVER_EXACT(FaultSkipDispatchBindingReset, "OLO_FAULT_SKIP_DISPATCH_BINDING_RESET",
                "FAULT (#1349 negative control): keep CommandDispatch's bound-texture, material and render-state "
                "caches across the frame-start ResetState(), every pass-entry InvalidateBindingCaches() and every "
                "InvalidateRenderStateCache(), so state changed behind the dispatcher's back is skipped as already "
                "in place. Re-creates a missing binding reset.")
OLO_LEVER_TEXT(FaultOmitOutOfBandDeclaration, "OLO_FAULT_OMIT_OUT_OF_BAND_DECLARATION",
               "FAULT (#1331 negative control): drop matching out-of-band declarations in RGBuilder while the access "
               "they declare still runs. \"Boundary\" drops every pass's declaration of it, \"Pass/Boundary\" one "
               "pass's. The out-of-band ledger must report the undeclared access. Read once; tests override it "
               "through RGOutOfBand::SetOmittedDeclarationFault.")
OLO_LEVER_EXACT(FaultSkipSceneRenderSettingsPublish, "OLO_FAULT_SKIP_SCENE_RENDER_SETTINGS_PUBLISH",
                "FAULT (#1796 negative control): SceneTransition::ApplySceneRenderSettings publishes nothing, so a "
                "scene that becomes the one a host draws keeps the previous scene's path, post-process stack and "
                "quality tier. Re-creates the missing activation reset of #1563 and #1601; the lifecycle soak's "
                "return-to-A comparison proves it sees it.")
OLO_LEVER_EXACT(FaultShortenTransientLifetimes, "OLO_FAULT_SHORTEN_TRANSIENT_LIFETIMES",
                "FAULT (#1349 negative control): end every transient's planned lifetime one pass before its last "
                "access, so the alias-slot assigner can hand its backing to another transient while it is still "
                "read. Re-creates an alias-lifetime error in the transient planner.")
OLO_LEVER_EXACT(FaultSkipGroomVsmInvalidation, "OLO_FAULT_SKIP_GROOM_VSM_INVALIDATION",
                "FAULT (#1523 negative control): submit no Virtual Shadow Map page invalidation for groom casters, "
                "so a moving coat leaves its old silhouette in the cached pages. Re-creates the gap #1380 shipped "
                "with; GroomSceneShadowVisualEvidenceTest proves its stale-page check sees it.")
OLO_LEVER_EXACT(FaultSkipGroomVsmLocalLayers, "OLO_FAULT_SKIP_GROOM_VSM_LOCAL_LAYERS",
                "FAULT (#1592 negative control): draw no groom caster into the Virtual Shadow Map's local-light "
                "layers, so a lamp the VSM serves casts no coat shadow. Re-creates the gap #1592 closed; "
                "GroomSceneShadowVisualEvidenceTest proves its lamp cases see it.")
OLO_LEVER_EXACT(FaultGroomShadowAtCoatExit, "OLO_FAULT_GROOM_SHADOW_AT_COAT_EXIT",
                "FAULT (#1533 negative control): make no opaque shadow copies for groom receivers, so every groom "
                "samples the sun's cascades and the local-light atlas at its coat's light-exit point -- outside the "
                "body -- and the body it grows on shadows none of its fur. Re-creates the receiver #1323 shipped "
                "with; GroomSceneShadowVisualEvidenceTest proves its body-shadow check sees it.")
OLO_LEVER_EXACT(FaultGroomNoOtherFur, "OLO_FAULT_GROOM_NO_OTHER_FUR",
                "FAULT (#1533 negative control): grooms that sample the opaque shadow copies never also sample the "
                "full map at their coat's light-exit point, so one coat's fur does not shadow another coat -- the gap "
                "the opaque copies left. GroomSceneShadowVisualEvidenceTest's coat-over-coat cases prove they see it.")
OLO_LEVER_INT(FoliageVsmCardLevel, "OLO_FOLIAGE_VSM_CARD_LEVEL", 0,
              "The first virtual-shadow-map clip level foliage casts through cards instead of its authored "
              "mesh (#1580). Unset, FoliageShadowInvalidation::FirstCardLevel chooses it from the levels' "
              "texel sizes; 16 (or more) casts the meshes into every level, the pre-#1580 behaviour, and 0 "
              "casts cards everywhere. The A/B lever for the cut-over's cost and its shadow shape.")
OLO_LEVER_EXACT(FaultVulkanStagingReuse, "OLO_FAULT_VULKAN_STAGING_REUSE",
                "FAULT (#1543 negative control): on Vulkan, upload GPU particle emit batches, GPU fluid emit batches "
                "and fluid body proxies into ONE persistent buffer each, rewritten in place, instead of a frame-arena "
                "range per batch -- so a dispatch still queued from an earlier frame reads the next batch. The "
                "VulkanPassSuite delayed-read tests prove they see it.")
OLO_LEVER_EXACT(FaultShadowFoliageCullCap, "OLO_FAULT_SHADOW_FOLIAGE_CULL_CAP",
                "FAULT (#1590 negative control): record a cascade or atlas region in one batch however many views it "
                "has, so every view past the foliage cull's shadow slots (FoliageGPUCuller::kMaxShadowViews) draws "
                "the whole island's foliage uncompacted -- the cost a point light's last cube faces paid before "
                "#1590. ShadowAtlasFoliageCullEvidenceTest proves its cull-coverage check sees it.")
OLO_LEVER_TRISTATE(CsmStaticCache, "OLO_CSM_STATIC_CACHE",
                   "Cache the static casters of the far directional cascades (#2091). Unset follows "
                   "ShadowSettings::CascadeCache.Enabled; 0 is the pre-#2091 path, cascade matrices included "
                   "(every caster redrawn into every cascade every frame); 1 forces the cache on.")
OLO_LEVER_TRISTATE(ShadowSavings, "OLO_SHADOW_SAVINGS",
                   "0 turns off what the directional cascades leave out when nobody can see it: the reuse of a still "
                   "cascade and the culling to the visible slice (#2091). On by default")
OLO_LEVER_EXACT(CsmStaticCacheRebuildEveryFrame, "OLO_CSM_STATIC_CACHE_REBUILD_EVERY_FRAME",
                "The cached cascades' A/B control (#2091): keep their stable matrices and the static/dynamic split, "
                "but redraw the static layer every frame. A steady frame must be bit-identical to the cached one; "
                "CachedShadowCascadeEvidenceTest compares them.")
OLO_LEVER_EXACT(FaultCsmStaticCacheNoInvalidation, "OLO_FAULT_CSM_STATIC_CACHE_NO_INVALIDATION",
                "FAULT (#2091 negative control): a cached cascade is redrawn only when its matrix or its textures "
                "change, never for a static edit (a moved, added or removed caster, a terrain, foliage or voxel "
                "revision). CachedShadowCascadeEvidenceTest's edit cases prove they see the stale shadow it leaves.")
OLO_LEVER_EXACT(FaultCsmStaticRebuildTargetLost, "OLO_FAULT_CSM_STATIC_REBUILD_TARGET_LOST",
                "FAULT (#2091): a cached cascade's static-layer rebuild draws nothing and reports its depth layer as "
                "not selected, as a failed Vulkan attachment view does. The cascade must then draw uncached that "
                "frame and rebuild on the next, never keep the unwritten layer; CachedShadowCascadeEvidenceTest's "
                "lost-target case checks both.")
OLO_LEVER_EXACT(FaultCsmMovingTargetLost, "OLO_FAULT_CSM_MOVING_TARGET_LOST",
                "FAULT (#2091): a cached cascade's moving-caster item in the main shadow region draws nothing and "
                "reports its depth layer as not selected, as a failed Vulkan attachment view does. The cascade must "
                "then be invalidated and rebuilt on the next frame, hold frame or not; CachedShadowCascadeEvidenceTest's "
                "lost-moving-target case checks it.")
OLO_LEVER_EXACT(ShadowCasterFullDetail, "OLO_SHADOW_CASTER_FULL_DETAIL",
                "Cast every rigid mesh's directional shadow with its closest level of detail in every cascade, as "
                "before #2196. The A/B control for the caster levels SelectShadowCasterLevels picks per cascade.")
OLO_LEVER_EXACT(InstancedFullDetail, "OLO_INSTANCED_FULL_DETAIL",
                "Draw every InstancedMeshComponent at its closest level of detail, on screen and in the sun's shadow "
                "cascades, as before #2354. The A/B control for the levels each instance takes. Read per frame; set at the "
                "start, KESTREL makes none while it loads.")
OLO_LEVER_EXACT(NoShadowPassBrackets, "OLO_NO_SHADOWPASS_BRACKETS",
                "Open no ShadowPass family or caster-class GPU bracket (ShadowBrackets::Scope, #1590); the pass's "
                "own bracket stays. The A/B lever for what the brackets cost: a VSM frame opens a class bracket "
                "per clip level.")
OLO_LEVER_EXACT(FaultCountAliasAsBacking, "OLO_FAULT_COUNT_ALIAS_AS_BACKING",
                "FAULT (#1342 negative control): book every view/alias RendererMemoryTracker::TrackAlias receives "
                "as its own BACKING allocation, so a view onto an existing image is counted twice in the physical "
                "totals. Re-creates the logical-versus-physical double count the memory report must reject.")
OLO_LEVER_EXACT(FaultKeepStaleTemporalHistory, "OLO_FAULT_KEEP_STALE_TEMPORAL_HISTORY",
                "FAULT (#1348 negative control): TemporalHistoryRegistry::Invalidate drops nothing, so a camera cut, "
                "a projection or render-scale change, a scene reset and a sampling-sequence restart all keep "
                "reading the previous lineage. Re-creates the gap TAA, SSR and the cloudscape shipped with before "
                "they joined the registry; the long-sequence reset-policy tests prove their stale-history check "
                "sees it.")

// --- Renderer memory --------------------------------------------------------
OLO_LEVER_INT(RendererMemoryBudgetMb, "OLO_RENDERER_MEMORY_BUDGET_MB", 1,
              "The GPU memory budget the renderer admits quality configurations against, in MiB (#1343). "
              "Replaces the device's own budget: the only way OpenGL, which reports none, can have one. Unset, "
              "Vulkan uses the OS-reported budget (VK_EXT_memory_budget) and OpenGL enforces nothing. "
              "Renderer3D::SetMemoryBudgetOverride (tests, olo_memory_budget_set) wins over this.")
OLO_LEVER_INT(CrowdNearPoseBudgetMb, "OLO_CROWD_NEAR_POSE_BUDGET_MB", 0,
              "What the near guests' posed vertices of all bodies and clips may hold together, in MiB. A clip "
              "that finds no room is skinned from its bones instead, with the same picture; 0 skins every near "
              "guest from its bones. Unset, it is an eighth of the renderer's memory budget, or 1024 while none "
              "is known (OpenGL, or OLO_RENDERER_MEMORY_ADMISSION_OFF). CrowdRenderer::SetNearPoseBudget (tests) wins over this.")
OLO_LEVER_EXACT(RendererMemoryAdmissionOff, "OLO_RENDERER_MEMORY_ADMISSION_OFF",
                "Admit every requested quality configuration whatever the memory budget says (#1343): no "
                "reduction, no recovery, no admission block in the memory report. The A/B control for a "
                "frame that looks reduced.")

// --- RHI --------------------------------------------------------------------
OLO_LEVER_TRISTATE(BindingContract, "OLO_BINDING_CONTRACT",
                   "Check every uniform block a draw or dispatch reads against its binding point's occupant: byte "
                   "range and declared layout (ADR 0025, #1330). A refused read is logged, counted and given the zero "
                   "block. \"0\" skips the check, for measuring its cost and as the off arm of its negative control; "
                   "unset or \"1\" runs it.")
OLO_LEVER_TOGGLE(BindlessDescriptorHeap, "OLO_RHI_BINDLESS",
                 "Route texture binding through the bindless descriptor heap. Defaults off so a machine "
                 "without the extension, and every headless test, takes the slot-based path.")
OLO_LEVER_TOGGLE(VulkanDedicatedBuffers, "OLO_VK_DEDICATED_BUFFERS",
                 "Use one VMA allocation per persistent vertex, index and storage buffer for heap A/B measurements.")
OLO_LEVER_TOGGLE(VulkanTraceBuffers, "OLO_VK_TRACE_BUFFERS",
                 "Log every Vulkan vertex/index/raw buffer's device-address range and VkBuffer at create "
                 "time, and every index BIND's range, buffer and resolved addressFlags — the currency for "
                 "pairing a GPU fault address, or a validation message naming a handle, back to its buffer "
                 "(#1200).")
OLO_LEVER_TOGGLE(VulkanPipelineStatistics, "OLO_VK_PIPELINE_STATS",
                 "Enable VK_KHR_pipeline_executable_properties and log every Vulkan pipeline's per-stage "
                 "driver statistics (registers, local memory, spills) when it is created — the measurement "
                 "for a shader whose stack the driver cannot back (#1807). Off by default: capturing "
                 "statistics can slow pipeline creation.")
OLO_LEVER_TRISTATE(VulkanParallelRecording, "OLO_VK_PARALLEL_RECORDING",
                   "Record independent work items (shadow cascades, atlas entries) on task workers into secondary "
                   "command buffers (#806). \"0\" runs every RecordParallel region inline on the render thread — "
                   "the one-thread A/B for a frame or validation difference; unset or \"1\" forks wherever the "
                   "device and the frame allow.")
OLO_LEVER_INT(VulkanParallelMinPackets, "OLO_VK_PARALLEL_MIN_PACKETS", 0,
              "Override every bucket replay family's fork threshold (#1340): a replay with fewer packets records "
              "inline. Unset keeps each family's measured default (CommandBucket::ReplayPolicyFor); \"0\" forks "
              "any replay that splits into two items. For threshold sweeps and the legacy-policy A/B (\"64\").")
OLO_LEVER_INT(VulkanParallelPacketsPerItem, "OLO_VK_PARALLEL_PACKETS_PER_ITEM", 1,
              "Override every bucket replay family's minimum packets per recording item (#1340). Unset keeps each "
              "family's default; the legacy policy is \"32\".")
OLO_LEVER_INT(VulkanParallelShadowMinWork, "OLO_VK_PARALLEL_SHADOW_MIN_WORK", 0,
              "Override the shadow pass's fork threshold (#1340): a region with fewer frustum-visible view x "
              "caster pairs records inline. Unset keeps the measured default; \"0\" forks every multi-view region, "
              "the pre-#1340 behaviour.")
OLO_LEVER_INT(VulkanParallelMaxItems, "OLO_VK_PARALLEL_MAX_ITEMS", 1,
              "Override every bucket replay family's maximum recording items per region (#1340), capped at 16. "
              "Unset keeps each family's default; the legacy policy is \"16\".")
OLO_LEVER_TRISTATE(VulkanAsyncCompute, "OLO_VK_ASYNC_COMPUTE",
                   "Submit the render graph's async-compute batches to a dedicated compute queue on a device "
                   "with a compute-only queue family (#808). \"1\" crosses wherever the device and the frame "
                   "allow. Unset creates the queue but keeps every batch on the graphics queue with a named "
                   "decline: the current submission makes the graphics queue wait for the whole batch, so "
                   "crossing measured +2.3 ms of GPU frame time and no overlap (#1341). \"0\" does not create "
                   "the queue at all, the only way to exercise the no-async-queue degrade path on hardware that "
                   "HAS one.")
OLO_LEVER_TRISTATE(VulkanPsoPrecache, "OLO_VK_PSO_PRECACHE",
                   "Request every pipeline the PSO manifest knows for a live shader before its first draw, and "
                   "create the requests on background workers within a per-frame budget (#1345). \"0\" makes "
                   "no requests, so every first use is a counted synchronous creation on the draw thread — the "
                   "A/B for what precaching removes. Misses are counted either way (olo_perf_pipeline_readiness).")
OLO_LEVER_TRISTATE(PsoSkipWhileCompiling, "OLO_PSO_SKIP_WHILE_COMPILING",
                   "What a mesh component does while a pipeline one of its draws needs is requested and still "
                   "compiling (#1651). \"1\": the whole component is left out of the frame, in every pass, shadow "
                   "included, and counted (olo_perf_pipeline_readiness: skips). \"0\": its draws create or wait for "
                   "the pipeline synchronously, counted as requested too late. Unset keeps the application's default: "
                   "the editor creates synchronously, a packaged runtime skips. A pipeline nobody requested is "
                   "created synchronously either way. Only a backend with pipeline objects (Vulkan) ever has one "
                   "compiling; OpenGL is unaffected.")
OLO_LEVER_TRISTATE(ScenePipelineGate, "OLO_SCENE_PIPELINE_GATE",
                   "Whether OloRuntime waits for a scene's pipelines before presenting it (#1886). \"1\": the "
                   "loading screen (at startup) or the previous scene (on a switch) stays up until every program the "
                   "new scene draws with (terrain, water, foliage) is created and no declared pipeline is queued or "
                   "being created, bounded by OLO_SCENE_PIPELINE_GATE_TIMEOUT_S. \"0\": the scene is presented at "
                   "once and its first frame creates what is missing on the draw thread. Unset: OloRuntime waits. "
                   "Only OloRuntime opens scenes through the gate; the editor ignores this lever and always presents "
                   "at once. Only Vulkan has pipelines to wait for; on OpenGL the gate opens at once.")
OLO_LEVER_NUMBER(ScenePipelineGateTimeoutSeconds, "OLO_SCENE_PIPELINE_GATE_TIMEOUT_S", 0.5f, 600.0f,
                 "How long the scene pipeline gate (OLO_SCENE_PIPELINE_GATE) waits before it presents the scene anyway "
                 "and logs, as an error, which pipelines were still pending (#1886; default 20 s).")
OLO_LEVER_INT(VulkanPsoPrecacheJobsPerFrame, "OLO_VK_PSO_PRECACHE_JOBS_PER_FRAME", 1,
              "How many requested pipelines the precache workers may START per frame (#1345; default 4). Work "
              "beyond the budget carries over to the next frame, so a large manifest spreads over frames "
              "instead of stalling one.")
OLO_LEVER_INT(VulkanPsoPrecacheWorkers, "OLO_VK_PSO_PRECACHE_WORKERS", 1,
              "Background threads creating requested pipelines (#1345; default 2). Each runs one driver "
              "compile at a time, never on a recording thread.")
OLO_LEVER_EXACT(VulkanRecordingCosts, "OLO_VK_RECORDING_COSTS",
                "Time the caller-side micro-costs of a RecordParallel fork — the per-item selection copy, the "
                "attachment and sampled-image pre-transitions, the frontend context seeding and the pipeline "
                "lookups — and report them per region through olo_perf_pass_timings (#1013). Exact \"1\" because "
                "the clock calls sit on the fork path itself: a typo must not silently pay for them.")
OLO_LEVER_TOGGLE(VulkanNoUnifiedImageLayouts, "OLO_VULKAN_NO_UNIFIED_IMAGE_LAYOUTS",
                 "Force optimal sampled-image layouts instead of optional unified layouts (restart required).")
OLO_LEVER_TOGGLE(VulkanNoHostImageCopy, "OLO_VULKAN_NO_HOST_IMAGE_COPY",
                 "Force every Vulkan texture upload back onto the staging buffer + one-shot submit path, "
                 "disabling the Vulkan 1.4 host-image-copy route (#809). The host route changes WHEN an "
                 "upload happens relative to the queue, so this is the A/B for attributing a frame or "
                 "validation difference to it without rebuilding the backend.")
OLO_LEVER_TOGGLE(VulkanAftermathCrashDumps, "OLO_VULKAN_AFTERMATH",
                 "Arm NVIDIA Nsight Aftermath GPU crash dumps and enable VK_NV_device_diagnostics_config "
                 "resource tracking, so a device loss writes a .nv-gpudmp and logs the page-fault RESOURCE "
                 "— its handle, format, extent, and whether its memory was already freed (#1198) — plus a "
                 "decoded .json next to the dump: the faulted warp mapped to a shader source line, and the "
                 "driver's automatic markers with CPU call stacks (resolve them with nv-aftermath-format -p "
                 "<pdb dir>) that name the command in flight (#1511). This is "
                 "the only source of that last fact: VK_EXT_device_fault gives an address and the NV "
                 "checkpoints give a pass, but neither says what lived there. Needs a build configured with "
                 "AFTERMATH_SDK_ROOT; without one this warns rather than going quiet. OFF by default — "
                 "resource tracking costs on every allocation, and it must be armed before device creation, "
                 "so it is a restart-required investigation switch, not a runtime toggle.")
OLO_LEVER_TOGGLE(VulkanAddressBindingReport, "OLO_VULKAN_ADDRESS_BINDING_REPORT",
                 "Enable VK_EXT_device_address_binding_report and record every GPU address range as the "
                 "validation layer binds and unbinds it, so a device-fault address resolves to the object "
                 "that owned it and to whether that object was already freed (#1198). A fault report then "
                 "says \"this VkImage, bound at X, UNBOUND at Y\" instead of a bare address. OFF by default: "
                 "the layer emits a debug-messenger message per allocation, so it costs on every bind — turn "
                 "it on for a fault investigation, not for a normal session. Debug builds only (it needs the "
                 "validation layer that implements it).")
OLO_LEVER_TOGGLE(VulkanNoRayTracing, "OLO_VULKAN_NO_RAY_TRACING",
                 "Refuse VK_KHR_acceleration_structure / VK_KHR_ray_query at device creation, so the RT "
                 "scene reports unsupported and builds nothing (#978). This is the A/B for \"is that frame "
                 "difference, validation error or device fault the acceleration-structure path's fault?\" — "
                 "and it is also the only way to exercise the unsupported-hardware fallback on a machine "
                 "whose GPU does support ray tracing.")

// --- Assets and bakes -------------------------------------------------------
// TEXT, not a toggle, and that is a correction: the variable NAMES THE OUTPUT
// DIRECTORY (IBLPrecompute writes "<value>/face0.png"), but two of its three
// read sites treated it as a plain on/off. So the documented `=1` switched the
// logging on and then wrote the face PNGs into a relative directory called "1",
// which does not exist, so stbi_write_png failed and no images appeared.
// Pass a real directory.
OLO_LEVER_TEXT(EnvironmentBakeDump, "OLO_ENV_BAKE_DUMP",
               "Directory to write the environment-bake diagnostics into: per-face HDR means, plus a "
               "tonemapped PNG per cubemap face. Set it to an existing directory; presence turns the "
               "diagnostics on.")
OLO_LEVER_TOGGLE(ModelImportDiagnostics, "OLO_MODEL_IMPORT_DIAGNOSTICS",
                 "Dump per-submesh material resolution and which texture landed in each PBR slot — the best "
                 "signal for a material/texture misbinding.")
OLO_LEVER_TEXT(PhysicsCacheDir, "OLO_PHYSICS_CACHE_DIR",
               "Override the directory Jolt cooked-shape caches are read from and written to.")
OLO_LEVER_TEXT(ShaderCacheDir, "OLO_SHADER_CACHE_DIR",
               "Override the directory the shader cache (SPIR-V, cross-compiled GLSL, program "
               "binaries) is read from and written to. Defaults to "
               "%LOCALAPPDATA%\\OloEngine\\ShaderCache — shared across every worktree on this "
               "machine, since the cache is content-addressed (issue #906).")
OLO_LEVER_TEXT(UsdPluginPath, "OLO_USD_PLUGIN_PATH",
               "Override where the USD importer looks for OpenUSD plugins.")

// --- Simulation bisection levers -------------------------------------------
// These answer "is this bug a threading bug?" by removing the parallelism
// without changing anything else. Exact-match where a typo silently disabling
// the parallel path would be a confusing performance cliff rather than a
// visible failure.
OLO_LEVER_EXACT(TerrainCpuLod, "OLO_TERRAIN_CPU_LOD",
                "Force the CPU terrain LOD selection path instead of the GPU quadtree descent.")
OLO_LEVER_EXACT(FoliageCpuCull, "OLO_FOLIAGE_CPU_CULL",
                "Submit every generated foliage instance instead of the GPU patch + instance cull (issue "
                "#1235). The A/B for the dense-scene timing claim, and the first question when foliage is "
                "missing from a frame: if it comes back under this, the cull removed it. Exact-match for the "
                "same reason OLO_TERRAIN_CPU_LOD is -- a typo here would be a silent performance cliff, not a "
                "visible failure.")
OLO_LEVER_EXACT(FoliageNoDensityLod, "OLO_FOLIAGE_NO_DENSITY_LOD",
                "Draw and cull every foliage layer as if it had not authored a density LOD (issue #1237): no "
                "distance thinning and no coverage-compensating scale-up. The other half of the foliage cost A/B "
                "(#1391) beside OLO_FOLIAGE_CPU_CULL, live and without a rebuild; group bounds keep the authored "
                "scale-up, so the cull can only keep more than it needs, never drop a drawn plant.")
OLO_LEVER_EXACT(FoliageNoFarLevels, "OLO_FOLIAGE_NO_FAR_LEVELS",
                "Draw far trees the way they were before #2093: every impostor on a full square card with three "
                "blended pictures at any size, and no layer stops at a least height on the screen. The A/B for what "
                "the far levels save and for whether one of them can be seen; live and without a rebuild.")
OLO_LEVER_EXACT(TerrainCpuPick, "OLO_TERRAIN_CPU_PICK",
                "Force the CPU terrain raycast (a 1-unit march over the CPU heightmap mirror) instead of the "
                "GPU pick pass (issue #717). The twin of OLO_TERRAIN_CPU_LOD, and for the same reason: when "
                "the brush cursor sits in the wrong place, the first question is which of the two paths put "
                "it there, and that has to be answerable without a rebuild.")
OLO_LEVER_EXACT(TerrainVtFullRebuild, "OLO_TERRAIN_VT_FULL_REBUILD",
                "Publish the terrain virtual texture's indirection map by rebuilding the whole thing (issue "
                "#715) instead of by incremental deltas (slice 2). The two are required to produce the "
                "SAME map, so a frame that changes with this on is an indirection bug and one that does not is "
                "somewhere else — and it is how the rebuild's GPU cost gets measured under real camera "
                "movement rather than only on the first frame.")
OLO_LEVER_EXACT(GameplaySchedulerSequential, "OLO_GAMEPLAY_SCHEDULER_SEQUENTIAL",
                "Run the gameplay system schedule on one thread — same systems, same derived order, no "
                "worker dispatch and a synchronous physics step.")
OLO_LEVER_TOGGLE(FluidSequential, "OLO_FLUID_SEQUENTIAL",
                 "Run the fluid solver sequentially.")

// --- Task system ------------------------------------------------------------
OLO_LEVER_TOGGLE(NoThreading, "OLO_NO_THREADING",
                 "Run ParallelFor inline on the calling thread.")
OLO_LEVER_TOGGLE(ForceMultithread, "OLO_FORCE_MULTITHREAD",
                 "Use the threaded ParallelFor path even on a single-core host. Applied after "
                 "OLO_NO_THREADING, so setting both leaves threading ON.")
OLO_LEVER_TOGGLE(DisableOversubscription, "OLO_DISABLE_OVERSUBSCRIPTION",
                 "Stop ParallelFor from oversubscribing the worker pool.")
OLO_LEVER_TRISTATE(TaskGraphDynamicPrioritization, "OLO_TASK_GRAPH_DYNAMIC_PRIORITIZATION",
                   "Force task-graph dynamic prioritization on or off, overriding the hardware-derived default.")
OLO_LEVER_TRISTATE(TaskGraphDynamicThreadCreation, "OLO_TASK_GRAPH_DYNAMIC_THREAD_CREATION",
                   "Force task-graph dynamic thread creation on or off, overriding the hardware-derived default.")
OLO_LEVER_INT(TaskGraphNumWorkers, "OLO_TASK_GRAPH_NUM_WORKERS", 1,
              "Pin worker-pool sizing to a fixed logical-core count regardless of the host's real core "
              "count, so a many-core dev box can reproduce a 2-core CI runner's scheduling regime "
              "(issue #281 — hardware_concurrency() ignores process affinity, so an affinity pin alone "
              "still spawns one worker per physical core).")
OLO_LEVER_INT(ParallelForYieldMs, "OLO_PARALLEL_FOR_YIELD_MS", 0,
              "Background-yielding timeout for ParallelFor, in milliseconds.")
// Bounds mirror Scheduler.h's kMaxOversubscriptionRatio. Non-finite must be
// rejected here, not downstream: inf >= 1.0f is true, and the resulting
// ceil(workers * inf) cast to i32 is undefined behaviour.
OLO_LEVER_NUMBER(TaskGraphOversubscriptionRatio, "OLO_TASK_GRAPH_OVERSUBSCRIPTION_RATIO", 1.0f, 64.0f,
                 "Worker-pool oversubscription ratio.")
OLO_LEVER_TRISTATE(VirtualShadowMapsStartup, "OLO_VSM_STARTUP",
                   "Override VSM enablement when ShadowMap initializes, including cooked runtime verification. "
                   "Unset preserves the authored default; later setting writes remain authoritative.")
OLO_LEVER_TRISTATE(VirtualShadowLocalLightsStartup, "OLO_VSM_LOCAL_LIGHTS_STARTUP",
                   "Override VSM local-layer enablement when ShadowMap initializes. Unset preserves the default; "
                   "off keeps point/spot lights on the atlas while directional VSM remains available.")
