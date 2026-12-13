# Terrain corridor masks

Use `OloEngine::CorridorMask::Rasterize` in `Terrain/CorridorMask.h` to accumulate corridors into a zeroed float grid. Pass the XZ of sample zero, positive X and Z spacing, width and depth in samples. Express every knot, half width and falloff in the same frame and units. For a height field use extent divided by resolution minus one. For a cell overlay start at the first cell centre.

The value at `z * Width + x` is one inside the corridor including round caps. It decreases linearly to zero across the optional outer falloff. Width interpolates between knots. Use one subdivision for surveyed polylines, or 2 through 1024 per span for a uniform Catmull-Rom spline with duplicated end controls. Pass the same knots to neighbouring tiles so the curve and shared samples agree. Branches combine by maximum in either order. To undo, rebuild the affected region from the remaining lines.

Use the positive samples as a grading region and the core for foliage exclusion (#1855), threshold the field for overlay classes (#1754), or blend groomed surface appearance with the weights (#1738). For continuous root positions on a sampled line, `DistanceToEdge` gives the same signed offset used by the rasteriser. The mask owns no terrain edits or save data.
