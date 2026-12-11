# Content definitions

**A game's gameplay definitions (buildings, vehicle types, tech nodes) are data files with stable
IDs, checked against schemas the game declares, and identified by one fingerprint of their
effective content.** The engine owns the loader, the validator and the fingerprint
(`OloEngine/Content/`, issue [#1843](https://github.com/drsnuggles8/OloEngineBase/issues/1843)); a
game owns its schemas and its data. KESTREL's are in
[content-definitions.md](../../OloEditor/KestrelProject/docs/validation/content-definitions.md).

## The pieces

| Piece | Where | What |
|---|---|---|
| `ContentTypeSchema`, `ContentFieldSchema` | `Content/ContentSchema.h` | a definition type: name, version, ID prefix, typed fields with bounds, defaults and references |
| `ContentDatabase::Build` | `Content/ContentDatabase.h` | parses files, validates, applies defaults, resolves references, fingerprints; all or nothing |
| `ContentDefinitionsAsset` (`.olocontent`) | `Content/ContentDefinitionsAsset.h` | a definition file as an AssetManager asset (`AssetType::ContentDefinitions`) |
| `GameModuleRegistry::AddContentType` | `Project/GameModule/GameModule.h` | a game module declares its schemas and its scheme name |
| `GameModuleHost::GetActiveContent` | `Project/GameModule/GameModuleHost.h` | the open project's content, rebuilt when a definition file changes |
| `OloEngine.GameContent` | `OloEngine-ScriptCore` | read-only C# access: IDs and typed fields |

## Content or a progression asset?

**World state that every player of a world shares, and that saves, replays and the state digest
depend on, is content; a character's progression is a progression asset.** A tech tree whose nodes
unlock buildings for a resort is content: it is pinned when the world starts, fingerprinted, and its
references to buildings and lift types are checked by the same validator
([KESTREL's research](../../OloEditor/KestrelProject/docs/gameplay/research.md), #1752). The game
module keeps the researched list and derives each node's status from it, the pinned definitions and
the calendar. `SkillTreeDatabase` ([ADR 0006](../adr/0006-progression-databases-as-assetmanager-assets.md))
is per-character RPG progression gated by level and skill points; it is neither pinned per world nor
part of a content fingerprint, so generalising it for a year gate would give the tree two sources of
truth. A gate other than a year (a research total, a reputation) is a schema field and a rule in the
game module, not an engine change.

## Declaring a schema

```cpp
ContentTypeSchema building;
building.Type = "Building";
building.Version = 1;                       // bump when a field's meaning changes
building.IdPrefix = "kestrel.building.";
building.Fields.Add(ContentFieldSchema::String("Name").Presentation());
building.Fields.Add(ContentFieldSchema::Integer("Cost").Range(i64{ 0 }, i64{ 1'000'000'000 }));
building.Fields.Add(ContentFieldSchema::Vec3("Size").Range(0.1, 500.0));
building.Fields.Add(ContentFieldSchema::ReferenceList("RequiresTech", "TechNode")
                        .Optional(ContentValue::MakeReferenceList()));

ContentTypeSchema tech;                     // the type RequiresTech refers to must be declared too
tech.Type = "TechNode";
tech.Version = 1;
tech.IdPrefix = "kestrel.tech.";

registry.SetContentScheme("kestrel-content");
registry.AddContentType(std::move(building));
registry.AddContentType(std::move(tech));
```

Field kinds: `String`, `Integer` (i64), `Number` (finite double), `Bool`, `Vec3`, `Vec4`, `Enum`,
`Reference` and `ReferenceList` (IDs of another type's definitions). Modifiers:

- `.Range(min, max)`: inclusive bounds; on a vector they apply to every component. An `Integer`
  takes `Range(i64{ a }, i64{ b })`, a `Number` or vector `Range(a, b)` in doubles; a range of the
  other kind, or on a field with no numbers, is a schema error rather than a bound that is never
  checked.
- `.Optional(default)`: the field may be left out and then takes the default. Without it the field
  is required.
- `.ScaleIntegerBy(multiplier)` converts an integer field from file units to effective units at
  database build. The multiplier must be positive and the scaled range must fit in `i64`.
  Bounds and defaults use file units. Readers and fingerprints use the scaled values.
- `.Acyclic()`: the references form a dependency graph that must have no cycle.
- `.Presentation()`: loaded and validated, but left out of the fingerprint (a display name, a
  colour). Renaming a label then does not make two results incomparable.

A schema mistake (a reference to an undeclared type, a default outside its own range) refuses the
module at start-up, like any other registration error.

## The file format

```yaml
# Comments are fine. One file may hold any number of definitions of any types.
Definitions:
  - Type: Building
    Id: kestrel.building.hut
    SchemaVersion: 1
    Name: Hut
    Cost: 250
    Size: [7, 4, 7]
```

- `Type`, `Id` and `SchemaVersion` are required in every definition; every other key is a field of
  that type.
- Files are `.olocontent` anywhere under the project's asset directory. The editor registers and
  hot-reloads them like any asset; the asset pack carries them into a cooked build, verbatim. An
  empty file fails the pack build, naming the file (`Definitions: []` is the smallest valid one).
- A definition file may be at most 16 MiB (`kMaxContentFileBytes`); a larger one is refused as
  unreadable, loose or packed, and is never cooked.
- A process that runs without an asset manager (the headless OloServer, which must not load GPU
  assets such as a scene's textures) reads the same files straight from the asset directory, under
  the same project-relative names, and logs that it does. The text, and so the fingerprint, is the
  same either way.
- The file layout is free: one file per definition, one per type, or one for everything gives the
  same content and the same fingerprint.
- One file under two names (a symlink beside its target) is read once, under the name that sorts
  first, both from disk and through the asset manager.

### Why YAML

The format is the engine's existing one, chosen after weighing it against the alternatives for this
slice (a recorded evaluation, not a final choice of KESTREL's modding format, which stays open under
EXP-16):

| | YAML (yaml-cpp) | JSON (nlohmann) | TOML |
|---|---|---|---|
| already a dependency and a loader pattern here | every asset serializer, scenes, projects | MCP and tooling only | no: a new dependency |
| comments for designers and modders | yes | no | yes |
| hand-editing a list of records | readable | brace and comma noise | arrays of tables get verbose |
| line numbers in errors | `YAML::Mark` | only from the parser's exception | parser-dependent |
| traps | `yes`/`no` read as booleans by lax readers; duplicate keys kept silently | duplicate keys kept silently | few |

The traps are closed by the validator, not by the format: scalars are parsed strictly by field kind
(`Bool` accepts only `true` and `false`, `Integer` only decimal digits with an optional leading
minus, `Number` only finite values),
and a key written twice in one map is an error.

## IDs

- **An ID is a stable name, never derived from a file name.** Moving or renaming a file changes no
  ID.
- Dot-separated segments of `a-z`, `0-9` and `_`, each starting with a letter, at least two segments,
  at most 128 bytes: `kestrel.lift.t_bar`.
- Every ID starts with its type's `IdPrefix`, so an ID says what it names wherever it is recorded.
- IDs are unique across all types and all files. A second definition with the same ID is an error
  naming both places; there is no override layer yet.
- Renaming an ID is a content change: the fingerprint moves, and anything that recorded the old ID
  no longer finds it.

## The validator's messages

Problems are collected across every file and definition, not only the first, sorted by file, line,
ID and field. Within one definition a check that needs its schema is skipped when the schema is
unknown: an unknown `Type` is reported, and that definition's `SchemaVersion` and fields are not
checked until the type is fixed. Each message has the form

```
Assets/Content/Buildings.olocontent:14: kestrel.building.hut.Size[1]: is -4, outside the allowed range [0.1, 500]
```

It refuses: a file that is not YAML or has no `Definitions` list; a definition without `Type`, `Id` or
`SchemaVersion`; an unknown type; a malformed or wrongly prefixed ID; a schema version this build does
not read (there are no migrations yet); an unknown key; a key written twice; a missing required field;
a value of the wrong kind, outside its range, non-finite, or not one of an enum's values; an empty
string; a reference to an ID no file defines or to another type; an ID listed twice in a reference
list; a duplicate ID; and a dependency cycle, named in full (`a -> b -> a`) on the definition where
the walk entered it.

One error refuses the whole content: `GameModuleHost::GetActiveContent` then has no database, logs
every error once, and says why in `Reason`. A game never runs on part of its content. Two more
refusals come from the host, not the files: a registered definition file that cannot be loaded
(reported alone, since building without it would only show its definitions as dangling references),
and a module that declares content types while the project holds no `.olocontent` file at all.

## The fingerprint

**The fingerprint is XXH64, through `CanonicalHasher`, of this sequence** (version 1,
`kContentFingerprintVersion`):

1. the string `olo-content`, the format version as u32, the game's scheme string;
2. for every type, in type-name order: a section named after the type, its schema version (u32), the
   number of its gameplay fields (u32), then each gameplay field in name order as its name and its
   kind (u8); then the number of its definitions (u64);
3. for every definition of the type, in ID order (bytewise): the ID, then the value of each gameplay
   field in name order: strings, enum values and references as strings, integers as i64, numbers and
   vector components as f64, booleans as one byte, a reference list as its count (u64) and its IDs in
   order.

What follows from it:

- **Identical effective content gives an identical fingerprint**, whatever the file layout, file
  order, definition order, key order, comments, quoting or number spelling (`80`, `8.0e1`), and
  whatever order a reference list is written in (it is a set: sorted, no duplicates).
- **Defaults are applied before hashing**: leaving out an optional field and writing its default are
  the same content.
- **Any change to a gameplay value, an ID, a definition's presence, a gameplay field's name or kind,
  a schema version or the scheme gives a different fingerprint.** Presentation fields do not reach it.
- Numbers are hashed as parsed, at double precision, with `-0` folded into `+0`.

`ContentDatabase::DescribeCanonicalForm()` prints the same sequence as text, one value per line, for
diffing two contents that fingerprint differently. A change to this definition bumps
`kContentFingerprintVersion` and the pinned value in `ContentDatabaseTest`.

The printed form is `<scheme>-v<version>:<16 hex digits>`:
`kestrel-content-v1:3f0c…`.

## Reading content

- **C++:** `GameModuleHost::GetActiveContent()` refreshes the project snapshot on the game thread.
  Runtime code uses `GetSceneContent(scene)` and `GetSceneContentFingerprint(scene)` to read the
  snapshot acquired at world start or checkpoint load. These calls perform no file I/O.
- A command can carry `ContentRef::FromId(id)` and resolve it with `ContentDatabase::Find(ref)`.
  The database refuses distinct IDs with the same 64-bit FNV-1a hash. IDs and handles agree across
  asset layouts, builds and processes. Commands that quote a price can validate that price at submit
  and apply.
- **C#:** `GameContent` reads the playing scene's snapshot. `GetIds`, `GetReference`, the typed
  getters and `Fingerprint` expose the definitions. `Revision` is a process-local catalog cache key.
  A getter throws when content is unavailable (`UnavailableReason`), an ID or field is absent, or
  the field has another kind. Outside a scene the catalog can refresh the project snapshot.
- **Lua:** not bound. Like the rest of the game-module contract (commands, state views), content is
  read from C#; KESTREL scripts are C# ([native-game-module.md](native-game-module.md)).
- **Where it is shown:** OloServer's `digest` console command and the editor's MCP tool
  `olo_game_state_digest` print the content fingerprint beside the state digest. OloServer also runs
  `digest` after every scene load, but only when the active module registers a state digest; a
  module with content types and no state digest shows its fingerprint through the explicit command. The host logs `[GameContent] '<module>': N definitions from M file(s), fingerprint …`
  each time it builds the content.
