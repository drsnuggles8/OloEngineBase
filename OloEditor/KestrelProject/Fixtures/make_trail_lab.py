"""Generate the #1742 forest test parcel from the current KESTREL build-mode scene."""

from pathlib import Path


PROJECT = Path(__file__).resolve().parents[1]
OUT = PROJECT.parents[1] / "build-cached"
PINES = PROJECT.parent / "SandboxProject" / "Assets" / "Models" / "Vegetation" / "pine"


def main() -> None:
    OUT.mkdir(exist_ok=True)
    heights = OUT / "TrailLab.pgm"
    # Three metres per cell. Each step drops 229.5 / 255 = 0.9 m.
    rows = (bytes([max(0, 255 - z)]) * 257 for z in range(257))
    heights.write_bytes(b"P5\n257 257\n255\n" + b"".join(rows))
    mesh = (PINES / "pine.obj").resolve(strict=True)
    albedo = (PINES / "Textures" / "pine_card.png").resolve(strict=True)
    forest = f"""    FoliageComponent:
      Enabled: true
      Layers:
        - Name: Trail lab pines
          MeshPath: {mesh.as_posix()}
          AlbedoPath: {albedo.as_posix()}
          Density: 0.045
          SplatmapChannel: -1
          ExclusionSplatmapChannel: 7
          ExclusionThreshold: 0.5
          MaxSlopeAngle: 55
          MinHeight: 8
          MaxHeight: 14
          ViewDistance: 1350
          FadeStartDistance: 1120
          UseAuthoredMesh: true
          MeshViewDistance: 100
          MeshFadeStartDistance: 70
          UseImpostor: false
          WindStrength: 0
          BaseColor: [0.09, 0.26, 0.13]
"""
    scene = (PROJECT / "Assets/Scenes/KestrelStart.olo").read_text(encoding="utf-8")
    replacements = {
        "Scene: KestrelStart": "Scene: TrailLab",
        "[-5000, 0, -5000]": "[-384, 0, -384]",
        "Assets/Terrain/SliceValley/SliceValley.terrain.json": heights.as_posix(),
        "WorldSizeX: 10000": "WorldSizeX: 768",
        "WorldSizeZ: 10000": "WorldSizeZ: 768",
        "HeightScale: 1500": "HeightScale: 229.5",
        "VirtualTextureEnabled: true": "VirtualTextureEnabled: false",
        "OpeningCapital: 10000": "OpeningCapital: 50000",
        "    TimeOfDayComponent:": "    TimeOfDayComponent:\n      TimeOfDayHours: 12\n      Paused: true",
        "    KestrelConstructionComponent:": (
            "    KestrelClockComponent:\n      DriveTimeOfDay: false\n      StartSpeed: 0\n"
            "    KestrelConstructionComponent:"
        ),
        "    KestrelGeoReferenceComponent:": forest + "    KestrelGeoReferenceComponent:",
    }
    for source, replacement in replacements.items():
        if scene.count(source) != 1:
            raise ValueError(f"Expected exactly one {source!r} in KestrelStart.olo")
        scene = scene.replace(source, replacement)
    path = OUT / "TrailLab.olo"
    path.write_text(scene, encoding="utf-8")
    print(path)


if __name__ == "__main__":
    main()
