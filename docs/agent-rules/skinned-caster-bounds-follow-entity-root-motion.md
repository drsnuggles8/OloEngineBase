# Skinned caster bounds follow entity root motion

For a skinned preview that travels through the scene, apply the travel to the entity transform so
classic directional shadow culling can follow it. Keep short pose offsets in the skeleton. When the
simulation supplies the entity transform, use in-place locomotion clips.

In KESTREL's skier preview, direct playback initially translated the skeleton root by tens of metres.
The visible skier reached the bottom of the run, but its shadow disappeared during the fall and
recovery. The classic shadow submission tested the transformed bind-pose AABB, which was still near
the starting line. With translation extracted to the scene entity through the animation component's
root-motion settings, the shadow returned at both checkpoints. Frame the camera to see the receiver
and caster at the end of the sequence when comparing those two paths.

The general case of conservative bounds for skinned deformation is tracked in
[#1964](https://github.com/drsnuggles8/OloEngineBase/issues/1964).
