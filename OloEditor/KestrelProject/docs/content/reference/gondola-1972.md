# Gondola with egg-shaped cabins, 1972: photographs and measures

For the third gondola of #2353. Collected on 27 December 2026; the search for measures is not finished. No photograph here has a free licence: linked, not stored. The small gondola before it:
[gondola-1954.md](gondola-1954.md); the one after it: [gondola-1986.md](gondola-1986.md).

## What there was

- In 1966 a French maker brought out a cabin for four of moulded polyester that everybody called "the egg"; many French resorts bought it
  ([Lyon Capitale](https://www.lyoncapitale.fr/?p=522471)).
- Le Mélezet at La Norma, 1972: a detachable gondola for four, the first in the Maurienne valley
  ([report](https://www.remontees-mecaniques.net/bdd/reportage-5265.html)). That site and its forum refuse a program; a person can open them. The forum's thread on these cabins is
  [number 441](https://www.remontees-mecaniques.net/forums/index.php?showtopic=441).

## What the photographs show

[Eight photographs of cabins for hire](http://www.aktion-evenement.com/locationtelecabinetelesiege.html), white, red, orange and blue:

- a moulded shell without an edge anywhere, widest below the windows, drawn in to a small foot; colour in the material, glossy;
- the door in the middle of the long side: two halves that part, a thick rubber lip where they meet, from the roof to the foot;
- windows of clear acrylic, blown like bubbles, that run round the ends of the cabin; a black rubber round each;
- a shallow panel pressed into the shell below each window;
- two moulded seats with a backrest at each end, not benches; a floor with round studs;
- an aluminium ski box on each half of the door, on a bent tube that holds the skis as well;
- one bracket in the middle of the roof, a fork with a bolt through it, for a single hanger.

## Measures

**No source gives any yet.** From the photograph of the white cabin, seen from the front, with an assumed height of 1.75 m from foot to roof: width at the waist about 1.75 m, at the foot about 1.3 m; window sill at
0.85 m, window head at 1.55 m. For comparison: four-seaters of 1974 to 1976 are 1.60 to 1.70 m long, 1.05 to 1.40 m wide and 1.60 to 1.80 m high (gondola-1954.md).

## For the model

- **Own design** (D-009): no maker's shape, badge or name. The task is "really round" (Planning, 26 December 2026): the 1954 cabin is bent sheet metal, this one is moulded.
- Towers: `tower` in `kestrel_tubelift_kit.py` of the branch `feature/kestrel-tube-chairs-2353`. Its hold-down form has plates on both sides of the wheels, which a detachable cabin cannot pass.
- The cabin's tools are those of the gondola of 1986 (`Shape`, `slab`, `pane`, `columns` in `kestrel_gondola_1986_kit.py`), as for 1954. A window that runs round an end needs a pane over several sides, which
  `pane` cannot do yet.
- What stands on the grip above the rope must lie more than 5.5 cm outside it, or it drives through the wheels before the valley station.
