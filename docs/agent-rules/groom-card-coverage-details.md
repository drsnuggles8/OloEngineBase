# Groom card coverage across the hand-over (#1428)

> The rules from this guide, without the stories: [groom-card-coverage.md](groom-card-coverage.md).

Read before touching `GroomLodBuilder`'s card widths, the per-role width compensation or
`GroomCardFibreScales` in `GroomStrandMesh.cpp`, the coat jitter in `GroomCoat.cpp`, the ribbon depth
or the ambient block in `GroomStrand.glsl`, `GroomAmbientDepth`, the card-tier bake in
`GroomRenderPass`, or `GroomAnimalsAcceptanceEvidenceTest`'s coverage and sky cases. The ladder's own
rules are in [groom-representation-lod.md](groom-representation-lod.md).

## The rules

1. **A card is as wide as its members COVER, as the strand shader draws them at the hand-over,
   never as wide as their sum.** Strands that share a clump cell overlap. On the long-coated horse
   the long-hair role's members cover 0.40 of their summed width, and a summed card tier drew 2.6x
   the coat at the hand-over. `GroomCardWidth::Covered` integrates, averaged over the directions
   around the card, the coverage of the members' bands widened to the pixel at `SourcePixelSize`.

2. **A card-tier self-shadow is baked at each GROUP's fibre area.** The volume stores fibre, and a
   card covers a different fraction of its members' fibre in every group: 0.9 of it in a body
   undercoat, a fifth of it in a dense tail. `GroomCardFibreScales` gives every drawn segment its
   group's base-over-level fibre ratio. A single groom-wide factor (2.7 on the long coat, 3.2 on the
   short) baked the body cards at two to three times their fibre and the tail's at two thirds of it.
   **Apply it wherever a pose is formed.** The GPU rest stream builds its pose in two places, and the
   first version scaled only one; the card tier then baked unscaled and read 25% lighter.

3. **A card carries its members' MEAN jitter, not one strand's.** The coat's length, width and shade
   jitter are per-strand draws. A card stands for N strands, so it gets amplitude / sqrt(N), per
   group (`CardTierCoat`). At the full amplitude a whole cluster's length moved together: long cards
   stood out as lone, dense lumps in the shadow volume, and the card tier darkened 15% more than the
   strands.

4. **A ribbon's depth is its fibre's FRONT SURFACE, one radius nearer than its axis.** A card's radius
   is centimetres. Drawn at its axis, the body hid the card's fringe wherever the skin curves towards
   the camera, and the long coat's card tier lost 9% of its coverage over the animal. Only the depth
   moves; the screen position and the velocity stay the axis's. Strand roots also leave a depth tie
   with the skin (+2% on the strand tier).

4a. **A ribbon's coat-shadow march toward a light starts on its tube's LIT side, one radius from the axis
   (#1533).** This is rule 4's reasoning applied to light, in `oloGroomCoatTauAndBody`. A card sits on its
   lock's centreline, the densest line in the volume, so a march from the axis shadowed every card
   fragment by its own lock. A viewer sees a lock's outer strands, not its centre, and under a
   converged volume the long coat's cards read 0.74-0.80 of the strands. From the lit side they
   read 1.05-1.06. A strand's radius is far below a voxel, so the strand tier is unchanged. The
   offset answers for the lit outer strands. A backlit card, whose viewer sees the lock's shaded
   side, therefore reads too bright.

5. **The strand budget's width compensation is PER ROLE, in the build.** One groom-wide `1 / achieved`
   widened unthinned guard hair 2.2x beside an undercoat at stride 7.

6. **Measure a hand-over in LINEAR quantities, apart, on a frozen pose, from the coat's open side.**
   - Coverage from the entity-ID target, and the coat's own linear luma from the HDR scene colour on
     those pixels, averaged over frames with no temporal resolve. There is no background subtraction:
     a dark coat over a lighter body turns background noise into signal.
   - Coverage, radiance (self-shadow at kappa = 0), shadow (lit over kappa = 0) and energy, reported
     separately. The old 8-bit |coat - body| contrast rose when the coat got DARKER, and hid a 30%
     loss.
   - **kappa = 0, not the component switched off.** Switching the volume off brings back the root ramp
     it replaces, so that arm measures shadow against ramp.
   - Freeze the clips, and keep the Near stop as the identical-strands control, which reads 1.
   - Look at each coat from its own open side. The first fixture put the short coat behind the long
     horse, and its numbers described a sliver of coat.

7. **Separate the representation from the shadow volume before blaming either.** The volume's result
   depends on its resolution and its march step, and differently for cards and strands (#1508). Pin
   both arms to one converged volume (128^3, half-voxel steps) to judge the representation.

8. **A card widens to what its members cover at the pixel it is drawn at (#1558).** Rule 1's
   covered width holds at the cook's pixel. Farther away the members cover more, toward their sum `S`:
   bands spread over an extent `E` cover about `(E + f)(1 - exp(-S / (E + f)))` of a pixel `f` wide.
   Each card point carries summed / covered (`GroomLodLevel::PointCoverageGrowth`, format v5). The
   shader fixes `E` from the cooked width at the cook's footprint and widens the card to the same
   curve at the pixel now (`GroomCardCoverageWiden`). On a lock about the size of the cook's pixel this
   predicts a second cook at 1.5-3x the footprint within 1.4%. Laws without `E` overshoot: the linear
   share of the footprint closed drew the dog's cards 13% over its strands at the hand-over, and the
   compact `f (1 - exp(-S/f))` up to 27%. Held at its cooked width, the adult dog's card tier fell
   10-15% short of every strand at 45 m.

8a. **A card reaches its growth only as far as it stands for a lock (#1595).** The stream carries
   `1 + reach (growth - 1)`, reach `(strands per card - 1) / 31` up to 1
   (`GroomCardCoverageGrowthReach`, in `GroomBuildSource::FromLevel`; 32 is the lock rule 8 was
   validated on). The horses (9 and 14 strands a card) cover their strands at 32 m without growth
   (1.145, 1.013), and full growth put the short coat at 1.211. Foxes (26-30) and dogs (45-127) fall
   4-15% short without it. With reach: short coat 1.167, long 1.035; the dogs are unchanged.

9. **The card cell sets how far a card averages its lock (#1558).** A wide card reads the body's
   shadow across its ribbon (receiving no scene shadow recovered a third of the dog's step) and shows
   its lock's mean tip, not its outer tips. In the original measurements, a cell of `0.012` root-UV
   units left the adult dogs' cards 7–9% darker than their strands. A cell of `0.009` met the 5%
   coverage and energy limits. **Size the cell by the strands a card stands for.** For the full-fur
   breeds (#1608, #1621) with 1.6–2.0 million strands, `0.009` gave over 100 strands per card
   and fell 5–10% short. The earlier `0.006` cook measured within 4% at each stop
   with 60–70 strands per card. The golden had 45 strands per card at `0.012`. The
   [current measurements](#the-dogs-hand-over-held-1533) supersede that result.
   `tools/dog-authoring/set_card_tier.py` re-authors a committed archive's cell. Widening the fibre
   lobes by the members' tangent spread does not help: 0.25 rad moved the step 1.2%.

10. **A card's sky is its members' visibility-weighted mean, not its outer strand's (#1625).** The
    ambient march runs along the fibre's eye-facing normal, nearly the view direction, so a member
    the eye sees well also sees the sky well. Taking each half of the lock as uniform, with qf and qb
    the transmittances of its viewer-side and far halves, the mean is (1 + qf^2) / 2 of what the
    viewer-side surface sees in front (exact for qf = qb; `oloGroomLockHalfTransmittance`,
    `GroomStrand.glsl`). That share scales only the paths that look out through the lock's near half
    (R, TRT, half the residual); the far half is in the table below. Single scattering, the occluder-only
    coats' branch, has no far half: every path, TT included, takes the one viewer-side march, so the
    share scales the whole term there. The surface is 0.6 of the
    cooked (unwidened) radius from the axis (`OLO_GROOM_LOCK_SKY_DEPTH`): the cooked radius is the
    members' covered width, not the lock's depth along the sky. Only the card tier runs it
    (`u_GroomCoatModes.w` bit 4); a gate on the lock's size against the march step switched it off
    and on across a coat. Sun off, uniform sky, converged volume, card over strand sky shadow on both
    horses from four directions (`GroomAnimalsAcceptanceEvidenceTest.TheCardTierShadowsTheSkyAsItsStrandsDo`):

    | march from | lock share | short coat | long coat |
    |---|---|---|---|
    | the drawn tube's surface (rule 4a) | none | 1.33-1.88 | 1.04-1.18 |
    | the axis | none | 0.50-0.69 | 0.91-0.95 |
    | 1.0 x cooked radius | yes | 0.99-1.17 | 0.97-1.00 |
    | 0.75 x | yes | 0.97-1.10 | 0.96-0.98 |
    | **0.6 x** | yes | **0.95-1.05** | **0.95-0.98** |
    | 0.5 x | yes | 0.92-1.01 | 0.93-0.96 |
    | 0.6 x, gated on the card tier (shipped) | yes | 0.95-1.05 | 0.94-0.96 |

    The short coat's residue at 1.0 x was its mane and tail alone (body-only coat 0.97-1.00,
    long-hair-only 1.09-1.23). Only the card tier sets bit 4, so the strand tier never runs the
    share and is unchanged; the half lock is integrated over its own segment, not as the difference
    of two whole-coat marches, whose step error exceeded a thin lock's depth. Rule 4a still holds for every light. At the SHIPPED coat-shadow
    LOD the short coat is inside one voxel and the march cannot resolve it: rule 11.

    **The far half takes no lock share.** The same argument gives qf qb of the far surface's sky
    behind the fibre, but the coats in that test are occluders only, whose ambient never reaches the
    far half; under dual scattering, the shipped default, it over-darkened the cards. Card over strand
    at each coat's hand-over side:

    | far half (TT, half the residual, back-scatter) | long coat | short coat |
    |---|---|---|
    | master's shader (no lock share anywhere) | 1.094 | 1.296 |
    | from 0.6 x, qf qb on TT and the back-scatter's coat | 0.903 | 0.848 |
    | from 0.6 x, no share behind | 0.963 | 0.902 |
    | from the drawn tube's surface, no share behind | 0.986 | 0.918 |
    | **from the drawn tube's surface, no share behind, back-scatter without the front share (shipped)** | **1.006** | **0.972** |

    The back-scatter is sky the coat behind returns, which reached that coat through its own
    surface, not through this lock's near half. The single-scattering cells do not move with any of
    these (0.944 / 1.001 at the same stop).

    The drawn tube carries the coverage widening, so the far march starts further out the further the
    card, where it is widest against its lock. It holds there: with the shipped form, card over strand
    (long coat / short coat) 1.007-1.008 / 0.964-0.973 at the hand-over and 1.015 / 0.998-1.002 at the Far stop (32 m), on
    Forward, Forward+ and Deferred.

## The cooked ambient depth (#1815)

11. **Where the coat volume's march step is longer than the coat's resolve length, both tiers shadow
    the sky by a depth the cook measured, not by the march.** The ambient march samples the volume at
    the midpoint of each step. Its first sample is half a step from the fragment, so it counts the
    fibre around the fragment only while half a step is shorter than that fibre is far. The shipped
    coat-shadow LOD is 64^3 with three halvings and a three-voxel step: on a horse the step is 13 cm
    close up and half a metre at the hand-over, against a mane a few centimetres thick. What the march
    returns there is where its midpoints fell, and a strand bake (16^3) and a card bake (8^3) put them
    in different places. Rule 10 cannot help: its half-lock integral reads the same diluted voxel.

    `GroomAmbientDepth` cooks three numbers per point of the base groom and of each card level, in
    one code (`Pack`; `.ologroom` v7, three bytes a point, in section 11 and in an array after each
    level's coverage growth):

    - **tau**: the fibre crossings between the point and the open sky, from a march of a converged
      volume of the groom (128^3, half-voxel steps: the guide's rule 8) along eight directions around
      the strand. A fragment a view shows is one that view sees well, so the directions are averaged
      weighted by the cube of what each sees (`BakeSettings::DirectionWeight`, measured below).
      The march is the shader's own (`GroomCoatShadow::SampleDensityVolume`), its 64-step bound
      included: a ray with more than 32 voxels of volume ahead is stepped at its span over 64. The
      converged frame the tiers are judged on is bounded the same way, so the cooked depth is that
      frame's answer and not a finer one.
    - **resolve length**: twice the mean distance of the fibre that occludes the point, over the same
      directions at the same weights: the march step whose first midpoint sample lands past that
      fibre. Never under one voxel of the cook's grid.
    - **far tau** (#1898): the coat BEHIND the fibre, which lights TT and half the residual under
      dual scattering. The far side of a view is the direction opposite it, so this is the coat's
      crossings along every direction's opposite, at the same weights; it costs no march the near
      side had not made. It is THE COAT ALONE, THROUGH THE WHOLE VOLUME, in either bake mode: the
      shader's march behind a fibre never counts the body (`oloGroomCoatTauAndBody(..., false, ...)`;
      `AMarchThatDoesNotCountTheBodyIsBitIdentical` pins it), so even in a volume that holds the body
      it runs on through the animal to the coat on its other side, and the body texel answers for
      the body. One depth therefore stands for both bake modes
      (`TheFarSideRunsOnThroughTheBodyToTheCoatBehindIt`); today only a volume with no body in it
      takes it, because a volume that holds the body keeps the march (a rest bake over a bound
      surface; below, #1922). A rest bake with no body marked, or with the body lever off, holds none
      and takes it, as a pose bake does: the term #1922 is about is the body's.

    **The body is rebuilt from the roots.** A groom carries no body, and around a fibre lying on the
    skin half the directions point into it. With nothing there they read as open sky: on the first
    version a root cooked shallower than the strand above it, whatever the coat's density
    (`ARootUnderACoatIsDeeperThanATipAboveIt`). The cook fits a plane to each two-voxel patch of
    roots, oriented by the hair's first segments, and a direction whose ray goes under the plane of a
    patch it passes counts for nothing. Planes, not body voxels: the volume is the coat's bounds, which
    end at the roots of a scalp or a lawn, so a shell under the skin had no voxel to mark. A patch that
    is not a plane (a thin leg, an ear with roots on both faces) gets none. A point that starts under
    its plane, or that the planes stop in every direction (a root in a fold), is cooked without them
    and counted (`BakeStats::PointsInsideBody`): fully occluded, with nothing around it to set a
    resolve length, it would be a black speck at every coat-shadow LOD.

    **A card point takes its members' mean**, weighted by what each member sees (`VisibilityMean`, in
    `GroomLodBuilder::BuildCardLevel`): rule 10's visibility-weighted mean, taken over the real
    members instead of over a volume. So the two tiers agree by construction wherever the cooked term
    is used, and the lock share fades out with the march it corrects.

    **The gate** (`GroomAmbientDepth::Gate`, `oloGroomAmbientDepthGate`) is
    `clamp(step / resolveLength - 1, 0, 1)`: closed while the step is no longer than the resolve
    length, open from twice it. A converged volume's step is half a voxel of the cook's grid and no
    resolve length is shorter than a voxel, so a converged cell never takes the cooked term
    (`NoResolveLengthIsShorterThanTheGridItWasCookedOn`). Per fragment and continuous, so it draws no
    seam across a coat the way rule 10's size gate did. Fully open, the viewer-side march and the
    lock's do not run.

    **The code rides in `GroomStrandVertex::Coords.y`**, which was a copy of `Side` that no shader
    read: the vertex is sixteen floats on the Vulkan pull path and has no spare lane. It crosses as
    the float's own bit pattern (tau in bits 0-7, far tau in 8-15), and that is why the resolve
    length has seven bits and sits in the exponent (`64 + code`, 65..191): a vertex pipeline may
    flush a denormal to zero and owes nobody a NaN's payload, so every cooked code has to be a
    normal number (`TheCodeIsThreeFieldsAndAlwaysANormalFloat`; the tint lane met the same thing).
    On disk a code is its three bytes (`FromBytes`). The length is rounded UP to its code, twelve an
    octave from 1 mm, so up to the last code (1.4 m) a decoded length is never under the cooked one
    and the gate never opens early. The vertex stage unpacks the bits and only the decoded three
    interpolate. Zero means "not cooked" and closes the gate, so
    a groom built in memory without `GroomLodBuilder::BakeAmbientDepth` shades as before. The bake
    goes BEFORE `BuildCardLevel`: `GroomAsset::Validate` holds the base and its levels to one answer,
    so a level built first cannot be attached to a baked base, and `BakeAmbientDepth` refuses a groom
    that already carries levels (theirs would stay pooled from the old base).

    **It is the depth of the coat the cook saw, and only that coat takes it.** The cook sees the asset
    at rest with each group's own density, width and length. An entity whose `GroomCoatComponent`
    hides a role, moves the undercoat's or the guard hair's density, length or width, or binds a
    region map draws other fibre: hide the undercoat and the strands left would stay as dark as the
    dense coat. Its build leaves the code out of the stream (`GroomCoatDrawsTheAssetsFibre`), says so
    (`GroomStrandMeshStats::AmbientDepthWithheld`), and that coat keeps the march on every tier, as
    does an inactive coat on a groom whose groups ask for anything, and a guides-only build. The first
    such build in a process says so in the log. Jitter keeps the depth (a strand varies about its own
    value). The cook bins each group's strands unclumped and uncurled, because a clump's cell and
    seed are the entity's: the acceptance horses clump at 0.2-0.7 and still read 0.94-0.99 of their
    converged sky, the converged volume binning the clumped strands as drawn. The pose and the
    simulation are not known. The shader scales tau by
    the groom's width scale.

    **A coat volume that holds the body keeps the march** (a rest bake over a bound surface: the
    benchmark scenes' coats, the fox fixture). Its body texel and the light forwarded behind the
    fibre are read from the same coarse volume, and at the shipped coat-shadow LOD they let through
    more sky than converged; master's march darkened the coat by about as much, and the cooked depth
    does not. Measured with the cooked depth on (dual scattering, Side view): the short coat's strands
    1.245 / 1.238 of their converged sky at the hand-over / far stop, against 1.069 / 1.052 with the
    march; with the body texel's shadow factors forced to 1 in both arms, 1.09-1.12 against 0.87. So
    the gate stays shut where `oloGroomCoatHoldsBody()`, and rest bakes move to the cooked depth
    together with a fix to that term (#1922).

    **The far half takes its own cooked depth under the same gate** (#1898). Left on the march it
    kept a share of the mismatch the near side lost: with only the near side cooked, the short coat's
    cards read 1.106-1.110 of its strands at the hand-over under dual scattering on the three paths
    (1.147 with the march on both sides; 1.056 under single scattering), its far stop 1.08, and the
    long coat 1.005 / 1.055. With the far half cooked too: 1.063-1.064 at the hand-over, 1.076-1.080
    at the far stop, the long coat 1.002-1.003; the strands 0.936-0.988 of their converged sky under
    dual scattering, against 0.76 for the short coat with the march.

    **Measured** (`GroomAnimalsAcceptanceEvidenceTest.TheCookedDepthHoldsTheSkyAtTheShippedShadowLod`:
    sun off, uniform sky, the shipped coat-shadow settings, GL Forward; directions Side, FrontQuarter,
    BackQuarter, Above; "march" is master's strand shader on the same binary). Card over strand sky
    shadow:

    | | march | cooked depth |
    |---|---|---|
    | short coat cards, hand-over (19 m) | 1.26 / 0.87 / 1.49 / 1.09 | 1.06 / 1.02 / 0.99 / 1.02 |
    | short coat cards, far (32 m) | 1.25 / 0.85 / 0.91 / 1.09 | 1.09 / 1.01 / 1.00 / 1.01 |
    | short coat, thinned Mid tier (14 m) | 0.80 / 0.88 / 0.70 / 0.86 | 1.01 / 1.00 / 0.98 / 0.99 |
    | long coat cards, hand-over | 1.12 / 1.04 / 1.15 / 1.11 | 1.00 / 0.99 / 0.98 / 0.98 |
    | long coat cards, far | 1.02 / 1.03 / 1.04 / 1.00 | 0.99 / 0.99 / 0.99 / 0.99 |
    | long coat, thinned Mid tier | 0.93 / 0.99 / 0.87 / 0.91 | 0.98 / 0.98 / 1.00 / 0.99 |

    Deferred and Forward+ read the short coat's eight card cells at 1.00-1.09 and 1.00-1.08.

    Two tiers that agree can both be wrong (a constant would make them agree), so the same test holds
    the strands at the shipped LOD against the strands on a converged volume, per view. Shipped over
    converged, the sixteen card-stop cells: short coat 0.56-0.82 with the march, 0.93-0.99 cooked; long
    coat 0.85-1.01 and 0.94-1.07. At the 5 m stop the strands keep 0.669 (long) and 0.576 (short) of
    the sky, against 0.674 and 0.595 converged; the march read 0.730 and 0.628 there. The owner
    accepted that move on 2026-11-30. The close-up
    moves, toward its converged value: a 13 cm step does not resolve these coats at 5 m either.

    The direction weight was chosen on that comparison (shipped over converged strands, long / short
    coat): 0.86-0.95 / 0.90-0.94 at 1, **0.94-1.07 / 0.92-0.99 at 3**, 0.98-1.14 / 0.94-1.03 at 8,
    1.00-1.17 / 0.95-1.06 at 32. The members' weight is the plain 1: at 0 the short coat's cards read
    0.66-0.83 of their strands, at 0.5 0.83-0.95, at 1 0.97-1.08 (direction weight 8).

    Under the sun and the flat fill (`TheCoatKeepsItsCoverageFromNearToFar`, which kept a black sky
    until this rule): the short coat's shipped cells read 1.13-1.19 energy (1.22-1.34 with the march)
    and the long coat's 1.01-1.04 seen energy (1.06-1.07). The short coat's CONVERGED cells read
    1.10-1.13 under that light with either shader: its cards cover 18-19% more pixels than its strands
    (rule 8a), which the sun's darker cards offset and ambient light does not (#1896).

    Cost: three bytes a point, 1.6 MB and 2.8 MB on the acceptance horses (546 k and 949 k points)
    and 27 MB on the largest committed coat (9.1 M points); the cook takes 0.5-1.6 s on the horses and
    bins the dogs' 7.7-9.1 M points from every second strand. On the GPU the `GroomPass` read -0.5% with
    the term under single scattering (97.21 ms against 97.68 ms) and +1.7% under dual scattering,
    the only mode whose far half marches (89.85 ms against 88.31 ms)
    (`ReportsTheGroomPassCostAtTheShippedShadowLod`: GL Forward, 1280x720, both horses at four stops,
    ladder and all-strands arms, each mode's sum of per-cell medians over six runs against six with
    master's strand shader on the same binary, arm order alternating, 2026-12-01). Odd against even
    runs of one arm differ by 0.5-1.3%: the term costs nothing measurable under single scattering
    and about 1.5% (0.1 ms on a pass of 4-10 ms) under dual. Single cells swing up to 8% either way.
    The cells whose gate is fully open skip the marches and are not measurably cheaper for it.

## Measured

`TheCoatKeepsItsCoverageFromNearToFar`, GL, frozen pose, ladder on / off, after #1533 (rule 4a,
and stand-ins that keep their guides' drape length). The first four columns are rule 6's quantities.
The last is seen energy (#1509): both frames over the union of the coats' pixels, backdrop
included. The contract holds on seen energy wherever the coat is a real share of the region.

| | coverage | radiance | shadow | energy | seen |
|---|---|---|---|---|---|
| long coat, 19 m, converged volume | 1.03 | 0.97 | 1.15 | 1.15 | **1.05** |
| long coat, 32 m, converged volume | 1.02 | 0.96 | 1.14 | 1.11 | **1.06** |
| short coat, 19 m, converged volume | 1.17 | 0.92 | 0.96 | **1.03** | |
| short coat, 32 m, converged volume | 1.14 | 0.86 | 0.95 | **0.94** | |
| long coat, 19 m, shipped shadow LOD | 1.03 | 0.99 | 1.16 | 1.18 | 1.09 |
| long coat, 32 m, shipped shadow LOD | 1.02 | 0.96 | 1.46 | 1.42 | 1.37 |
| long coat, 19 m, Deferred / Forward+ / Deferred MSAA 4 | | | | 1.21 / 1.20 / 1.21 | 1.12 / 1.12 / 1.14 |

On a converged volume the card tier keeps every coat within 10%, and the evidence test asserts that.
The short coat's seen energy is ill-conditioned (a coat share of 0.05), so it falls back to
per-pixel energy. At the shipped shadow LOD the hand-over bakes the strands at 16^3 and the cards at
8^3, and the long coat's cards read up to 1.4x the strands' energy there. Holding 64^3 through the
hand-over removes it but costs 3-4 ms of bake CPU per frame for three walking animals. That is filed
as #1508, and the shipped cells hold a gross guard (0.75-1.40). The 32 m cell sits near its ceiling.

The short coat's cards cover 1.14-1.18 of its strands (rule 8a). At range this coat is mostly mane and tail,
flat fans seen face-on, and a card's width is the members' coverage averaged over every direction.

## The dog's hand-over, held (#1533)

`DogShowcaseEvidenceTest.TheCardHandOverStepsTheCoatWithinTheNearLaddersBar` holds the camera at
17-27 m (the hand-over happens in at about 16 m and out at about 22.5 m at 1920x1080) and compares the
coat on cards with the same coat on strands at the same visibility step. `m_CardPixelSize` 0.5 is the
smallest threshold the policy keeps; 0 reads as unset and falls back to 256. Cards cover 0.9-1.6% more
and send 3.6-4.8% less light, inside the near ladder's 5% step bar.

For #1879 the December 6 AMD showcase measured cards in both arms after a strand-cache
demotion. With the actual tiers verified on OpenGL, the `0.006` root-UV cells gave first-stop energy
ratios of 0.948 for Bernese and 0.946 for Samoyed. Re-cooking the card tier with `0.005` cells
raised those ratios to 0.971 and 0.959 respectively. All four stops per breed passed the
original 5% coverage and energy limits. The base groom sections and bindings matched
byte-for-byte in both cooks.

The split at 22 m is a record, printed only with `OLO_DOG_HANDOVER_SPLIT=1` (since #1659; it is twelve
more holds). Cards over strands in energy (#1533's puppy): 0.960 shipped, 0.953 at kappa 0,
0.941 without the sky, 1.110 with single scattering only, 0.985 unlit. Unshadowed, cards are darker
than their strands in every lobe; the coat's self-shadow darkens the strands more, which offsets most
of it. The adult dogs (#1558) broke that balance at a cell of `0.012` root-UV units (0.91–0.94).
The test runs for every breed at the golden's distances scaled to the dog.

## What does not help

- **The exact geometric union** (`SourcePixelSize = 0`), or a cook at the real hand-over size: the
  coverage moves 1-2%.
- **A per-POINT fibre scale** instead of per group: within 2-3% of per group on both coats, and it
  needs a format change.
- **`MaxWidthCompensation` in the pass stats.** It is a maximum over every groom drawn.
