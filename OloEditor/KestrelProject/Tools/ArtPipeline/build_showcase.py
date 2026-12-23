"""Write Assets/Scenes/KestrelArtShowcase.olo: every KESTREL 1950s model placed by hand (#1930).

    python OloEditor/KestrelProject/Tools/ArtPipeline/build_showcase.py

The scene is for looking at the art in the game's light: the resort buildings in a row, and
each lift laid out along a short straight line (valley station, towers, top station) with its
carriers hung at the rope attachment points of Assets/Models/Lifts/README.md. The rope itself
and moving carriers are #1744's. Models are named by their handles in AssetRegistry.oar, so
open the project in the editor once after adding a model (it registers it), then rerun this.
"""

from __future__ import annotations

import struct
import sys
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[2]
REGISTRY = PROJECT / "AssetRegistry.oar"
SCENE = PROJECT / "Assets" / "Scenes" / "KestrelArtShowcase.olo"
ID_BASE = 193000000000000


def handles() -> dict[str, int]:
    """Project-relative path -> handle, from the v3 registry (scripts/check_asset_registry_no_cache.py)."""
    data = REGISTRY.read_bytes()
    version, count = struct.unpack_from("<II", data, 0)
    if version != 3:
        raise SystemExit(f"{REGISTRY}: registry version {version}, this script reads 3")
    offset, out = 8, {}
    for _ in range(count):
        handle, _type, length = struct.unpack_from("<QII", data, offset)
        offset += 16
        out[data[offset : offset + length].decode("utf-8").replace("\\", "/")] = handle
        offset += length
    return out


class Scene:
    def __init__(self, registry: dict[str, int]):
        self.registry = registry
        self.lines: list[str] = []
        self.next_id = ID_BASE + 1

    def entity(self, tag: str, translation=(0, 0, 0), rotation=(0, 0, 0), scale=(1, 1, 1), extra: str = "") -> None:
        fmt = lambda v: "[" + ", ".join(f"{x:g}" for x in v) + "]"
        self.lines.append(
            f"  - Entity: {self.next_id}\n    TagComponent:\n      Tag: {tag}\n    TransformComponent:\n"
            f"      Translation: {fmt(translation)}\n      Rotation: {fmt(rotation)}\n      Scale: {fmt(scale)}\n" + extra
        )
        self.next_id += 1

    def model(self, tag: str, path: str, translation, yaw_degrees: float = 0.0) -> None:
        key = "Assets/" + path
        if key not in self.registry:
            raise SystemExit(f"{key} is not in AssetRegistry.oar: open the project in the editor once to register it")
        import math

        self.entity(tag, translation, (0, math.radians(yaw_degrees), 0),
                    extra=f"    MeshComponent:\n      MeshSourceHandle: {self.registry[key]}\n      Visible: true\n")


def build(registry: dict[str, int]) -> str:
    s = Scene(registry)
    s.entity("Showcase camera", (-38, 34, -62), (-0.42, -2.55, 0),
             extra="    CameraComponent:\n      Camera:\n        ProjectionType: 0\n        PerspectiveFOV: 1.2217305\n"
                   "        PerspectiveNear: 0.3\n        PerspectiveFar: 20000\n        OrthographicSize: 10\n"
                   "        OrthographicNear: -1\n        OrthographicFar: 1\n      Primary: true\n      FixedAspectRatio: false\n")
    s.entity("Sun", extra="    DirectionalLightComponent:\n      Direction: [-0.50, -0.77, -0.39]\n      Color: [1, 0.95, 0.86]\n"
                         "      Intensity: 2.6\n      CastShadows: true\n      MaxShadowDistance: 400\n"
                         "    ProceduralSkyComponent:\n      EnableSkybox: true\n      EnableIBL: true\n      CubemapResolution: 128\n")
    s.entity("Snow", (0, -0.5, 60), scale=(2000, 1, 2000),
             extra="    MeshComponent:\n      Primitive: 1\n    MaterialComponent:\n      AlbedoColor: [0.86, 0.89, 0.94]\n"
                   "      Metallic: 0\n      Roughness: 0.62\n")
    # The resort buildings in a row along -X, fronts facing +Z.
    x = -24.0
    for name, width in (("Hut", 7), ("HutSnow", 7), ("FirstAidHut", 6), ("TicketOffice", 10), ("SkiSchool", 15), ("Restaurant", 20), ("TicketOfficeSnow", 10)):
        folder = name.removesuffix("Snow")
        s.model(name, f"Models/Buildings/{folder}/{name}.gltf", (x - width / 2, 0, 0))
        x -= width + 6
    s.model("SkiRack", "Models/Props/SkiRack/SkiRack.gltf", (-56.5, 0, 6.2), 10.0)
    s.model("Parking", "Models/Buildings/Parking/Parking.gltf", (-60, 0, 34))
    # Each lift along +Z from its valley station: three towers and the top station.
    lifts = (("SingleChair", 2.4, 8.91, 0.0), ("DoubleChair", 4.2, 10.91, 26.0), ("TBar", 3.0, 7.41, 52.0))
    for lift, gauge, rope_y, x0 in lifts:
        base = f"Models/Lifts/{lift}/{lift}"
        s.model(f"{lift} valley station", base + "ValleyStation.gltf", (x0, 0, 0))
        towers = (32.0, 72.0, 112.0)
        for k, z in enumerate(towers):
            s.model(f"{lift} tower {k + 1}", base + "Tower.gltf", (x0, 0, z))
        s.model(f"{lift} top station", base + "TopStation.gltf", (x0, 0, 148.0))
        # Carriers on the rope between the towers: uphill on +x, returning on -x (turned round).
        for k, z in enumerate(range(40, 110, 12)):
            s.model(f"{lift} carrier up {k + 1}", base + "Carrier.gltf", (x0 + gauge / 2, rope_y - 0.6, z))
            s.model(f"{lift} carrier down {k + 1}", base + "Carrier.gltf", (x0 - gauge / 2, rope_y - 0.6, z + 6), 180.0)
    # The rope tow on the beginners' slope beside the village.
    s.model("Rope tow drive", "Models/Lifts/RopeTow/RopeTowDrive.gltf", (78, 0, 0))
    for k, z in enumerate((25.0, 50.0, 75.0)):
        s.model(f"Rope tow post {k + 1}", "Models/Lifts/RopeTow/RopeTowPost.gltf", (78, 0, z))
    s.model("Rope tow return", "Models/Lifts/RopeTow/RopeTowReturn.gltf", (78, 0, 100))
    header = ("Scene: KestrelArtShowcase\nVersion: 2\n"
              "# Generated by Tools/ArtPipeline/build_showcase.py (#1930): the 1950s lifts and buildings in the\n"
              "# game's light. Rerun it after registering a new model; do not edit by hand.\nEntities:\n")
    return header + "".join(s.lines)


def main() -> int:
    text = build(handles())
    SCENE.write_text(text, encoding="utf-8", newline="\n")
    print(f"wrote {SCENE.relative_to(PROJECT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
