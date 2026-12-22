# Mesh batches, occlusion culling and records a static model keeps

Read before touching `Renderer3D::DrawMesh`, `SubmitMeshesParallel`, `Occlusion/*`,
`Scene/ModelRecordCache.*` or `GPUScene::RetainStaticGroup`. From
[#2106](https://github.com/drsnuggles8/OloEngineBase/issues/2106) and
[#1935](https://github.com/drsnuggles8/OloEngineBase/issues/1935).

## Submission

1. **A mesh draw has one implementation, in steps.** `SelectMeshDraw` (level, frustum),
   `ResolveMeshOcclusion`, `ResolveMeshDrawMaterial` (program, stream, frame-table indices),
   `BuildMeshPacket`. `DrawMesh` runs them in a row; `SubmitMeshesParallel` runs the first and last on
   workers and the others on the calling thread. Put a new rule in a step, never beside one. The
   batch used to have its own transcription, and every model of 32 or more meshes lost occlusion
   culling, the debug route, the far-field stage and the cull statistics without an image showing it.
2. **A step that touches shared state runs on the calling thread.** The occlusion state, the frame's
   material and render-state tables, the statistics and the thread's debug-draw request are shared.
   `SelectMeshDraw` and `BuildMeshPacket` read `s_Data` and write only their result.
3. **Packets reach the bucket in descriptor order.** Give `CommandBucket::SubmitPacketParallel` the
   packet's position as its slot. Merged in the order the workers happened to run, draws with equal
   sort keys would change order from frame to frame.
4. **Submit a scene block as one batch.** A batch below 32 descriptors stays on the calling thread,
   and each distinct material is resolved once per batch. One call per model did neither for KESTREL.

## Temporal occlusion culling (`RendererSettings::OcclusionCullingEnabled`, off by default)

5. **An answer is about a box and a frame, not about an object.** `ResolveOcclusion` culls a draw only
   when its bounds lie inside the tested box and the answer is newer than the last gap in the object's
   history. That covers a level switch, a proxy outside the base mesh, a moved object, an object that
   was off screen and a recycled query index without a case for each.
6. **No result is not "visible".** A query stays in flight until the GPU answers, however late, and an
   object keeps its last verdict while nothing new is known. Reading an untested frame as visible
   drew every hidden object every other frame.
7. **One query per object and frame.** Every submesh adds its box with
   `OcclusionCuller::QueueBoundingBox`, which merges them. Vulkan rejects a second begin in a frame.
8. **Test the boxes where the depth is complete**: after the scene pass's colour draws, on every path.
   Before them the depth buffer is cleared unless a depth prepass ran.
9. **Do not test an object whose box holds the camera.** The box is behind everything and reads as
   hidden.

## Records a static model keeps

10. **What decides a record or a caster is compared in `ModelRecordCache::StillDescribes`.** A new
    per-mesh input (a component field, a mesh property) goes there and in `Rebuild`, or an edit to it
    does not reach the frame until something else changes.
11. **Do not cache material content.** `ReadMaterial` reads it once per material and view frame, so an
    edit in place shows at once.
12. **A retained group equals a staged one, byte for byte.** Extend
    `GPUScene.RetainedGroupsHoldTheSameRecordsAsStagingEverythingAgain` with any new input of an
    instance record, and clear `m_Settled` or add to `reuseSettled` when a record depends on something
    outside its own input (today: the render origin, and the geometry and material handles).
13. **Suspect a stale record or shadow? Set `OLO_RENDERER_RESTAGE_MODEL_RECORDS=1`.** It rebuilds
    every entry every frame. A frame that changes names the cache.

Tests: `ResolveOcclusionRule.*`, `AllPaths/TemporalOcclusionEvidence.*`, `ModelFleetScene.*`,
`GPUScene.RetainedGroups*`,
`RendererStateMachineEvidence.BothSubmissionBranchesBuildTheSamePacketsWithOcclusionCulling`.
