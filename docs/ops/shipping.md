# Shipping a game to Steam

Issue [#894](https://github.com/drsnuggles8/OloEngineBase/issues/894), the last of the four
shipping gates filed alongside epic #878 (*Drift*). `GameBuildPipeline` (see
[GameBuildPipeline.h](../../OloEngine/src/OloEngine/Build/GameBuildPipeline.h)) turns an active
editor project into a self-contained game folder — this document covers everything **after**
that: what of the folder actually ships, how it's identified, how it gets uploaded, and what a
person still has to do by hand.

**Explicitly out of scope** (per the issue): store page assets, trailers, pricing, review
scheduling.

## Table of contents

- [Depot layout](#depot-layout)
- [Build identity](#build-identity)
- [Player settings](#player-settings)
- [Installer decision](#installer-decision)
- [steamcmd upload automation](#steamcmd-upload-automation)
- [Doing a real publish](#doing-a-real-publish)
- [KESTREL playtest candidate](#kestrel-playtest-candidate)

## Depot layout

`GameBuildPipeline::Build` writes this structure (Windows target shown — see
[GameBuildPipeline.h](../../OloEngine/src/OloEngine/Build/GameBuildPipeline.h) for the Linux
differences):

```
OutputDirectory/GameName/
├── GameName.exe
├── *.dll
├── game.manifest
├── config/renderer.yaml
├── Assets/
│   ├── AssetPack.olopack
│   └── <loose .lua scripts, loose runtime textures, files scenes reference by path>
├── Config/
│   └── InputActions.yaml
├── Scenes/
│   └── *.olo
├── assets/
│   ├── shaders/
│   ├── ShaderPack.osp        (optional, issue #908)
│   ├── fonts/                (optional)
│   ├── textures/             (optional)
│   └── <engine files scenes reference by path>
├── mono/
│   ├── lib/
│   └── etc/
└── Resources/
    └── Scripts/
        ├── OloEngine-ScriptCore.dll
        └── <project script assembly>.dll
```

Nobody had drawn the line on what of this a Steam depot actually needs. It does — **every file the
pipeline writes ships**, because the pipeline already only writes files the runtime reads at
some point (this was true before #894; it's the reason the depot line turned out to be short).
The include/exclude decisions that matter are about what a naive "just zip the build output
folder" approach would drag in that the pipeline does **not** write:

| Path | Ship? | Why |
|---|---|---|
| `GameName.exe` / `*.dll` | **Ship** | Entry point + runtime-adjacent dependencies (Windows only — Linux has no DLLs). |
| `game.manifest` | **Ship** | Names the packed game's start scene and the staged app assembly through `ScriptAssembly`. |
| `config/renderer.yaml` | **Ship** | Read before the window opens; a missing file falls back to OpenGL, but shipping it makes the default explicit rather than accidental. |
| `Assets/AssetPack.olopack` | **Ship** | The packed asset content. |
| `Assets/<loose .lua / textures>` | **Ship** | Resolved by asset-relative path at runtime (`Project::GetAssetFileSystemPath`) — see `CopyScriptFiles`'s doc comment. Not optional; the game breaks without them. |
| `Assets/…`, `assets/…` files a scene names by path | **Ship** | A foliage layer's `MeshPath` (and the `.mtl` and textures it opens), leaf maps, an animated mesh's `FilePath`: opened through `ResolveContentPath`, never through the pack. `StageSceneReferencedContent` copies each to the same relative path; a missing one draws its fallback (a flat card, no impostor) and says so only in the log (#1392). The build logs every reference it could not stage. |
| `Config/InputActions.yaml` | **Ship** | Default bindings. Deliberately **writable** — `RuntimeInputRebindMenu` overwrites this exact file when the player rebinds a control, so it must live inside the installed depot tree, not in a read-only resource pack. |
| `Scenes/*.olo` | **Ship** | Loaded from disk at runtime; the asset registry doesn't track `.olo` files. |
| `assets/shaders/` | **Ship** | Fallback source the runtime compiles from when no shader pack is staged. |
| `assets/ShaderPack.osp` | **Ship, when present** | Pre-compiled SPIR-V — cuts first-launch shader compile time. Its absence is not an error (#908); older builds and non-CI-baked local builds simply don't have one. |
| `assets/fonts/`, `assets/textures/` | **Ship, when present** | Non-fatal if missing (falls back to the built-in font); ship them when the project has them. |
| `mono/lib/`, `mono/etc/`, `Resources/Scripts/*.dll` | **Ship (Windows only)** | Required for C# scripting. `IsScriptingAvailableOnPlatform` already makes this a no-op on Linux — nothing extra to exclude there. |

### What must NOT reach the depot

None of these are things `GameBuildPipeline` writes today — they're the mistakes a
"skip the pipeline, just zip `build-cached/…/OloRuntime/`" shortcut would make, called out
explicitly so nobody reaches for that shortcut:

- **Debug symbols (`.pdb`, `.ilk`)** — never produced by the pipeline (it copies the runtime
  *binary*, not the build tree it came from), but flagged here as a standing decision: the retail
  depot ships **no** debug symbols. Keep them locally (or in a separate symbol store) for
  post-mortem debugging; revisit only if Steam's minidump/crash-report symbol upload is adopted.
- **`steam_appid.txt`** — the developer-only App ID 480 (Spacewar) affordance documented in
  [build.md](build.md#steamworks-sdk-optional--you-must-obtain-it-yourself). Already git-ignored;
  `Publish-ToSteam.ps1` refuses to run if one is found inside the content root (see below).
- **The build tree itself** — `vcpkg_installed/`, `CMakeCache.txt`, object files, `.git/`. None of
  these are ever inside `OutputDirectory/GameName/`; called out only because "zip the whole repo"
  is the failure mode this line exists to prevent.
- **The Linux `.desktop` entry, `OloGameLauncher.sh`, and optional `icons/game-icon.*`, on the
  Steam depot specifically.** These files are **shipped** whenever `GameBuildPipeline` emits
  them; the Steam upload templates do not exclude them. They are for plain tarball/itch.io-style
  distribution, where the desktop entry uses `%k` to find the wrapper after the folder moves and
  the wrapper refreshes `Icon=` from the packaged icon. Steam owns its launcher (Big Picture /
  library entry), so it does not use these otherwise harmless files.

### Per-platform depots

Today there is one depot: Windows, because `IsBuildTargetSupportedOnThisHost` only supports
building for the host platform and this project's host is Windows. A Linux depot is a **direct
consequence of #892** (the Linux/Proton editor decision): if that gate lands on native Linux
rather than relying on Proton to run the Windows build, add a second Steam depot ID with the
Linux build's own `contentroot` — the layout table above already documents the Linux differences
(no DLLs, no `mono/`, no `Resources/Scripts/`). Until #892 resolves, Linux players run the Windows
depot under Steam's own Proton compatibility layer, which needs no second depot at all.

## Build identity

*"The piece whose absence hurts most after launch and costs least to add before it."*

`OloEngine/src/OloEngine/Core/BuildInfo.{h,cpp}` exposes the configured version and timestamp.
Every engine build runs `cmake/BuildIdentity.cmake` to refresh Git state before compiling
`BuildInfo.cpp`. Keep the checkout unchanged throughout the build.

- `BuildInfo::GetEngineVersion()` — the static semver (`CMAKE_PROJECT_VERSION`, currently
  `"0.0.1"`).
- `BuildInfo::GetGitHash()` — a 10-char abbreviated commit hash (`git rev-parse --short=10 HEAD`),
  or `"unknown"` outside a git checkout.
- `BuildInfo::GetGitDescribe()` — `git describe --tags --always --dirty`, for display; falls back
  to the abbreviated hash when the checkout has no tags (true of this repo today). This is
  display-only — see `IsWorkingTreeDirty()` below for why nothing parses its `-dirty` suffix.
- `BuildInfo::GetBuildTimestamp()` — the UTC configure-time timestamp, ISO 8601.
- `BuildInfo::IsWorkingTreeDirty()` — whether the working tree had uncommitted changes to tracked
  files at build time. `git diff --no-ext-diff --quiet HEAD --` checks content even if the
  index has stale timestamps. A tag named `release-dirty` can give a clean checkout a
  `-dirty` suffix in `GetGitDescribe()`, so only exit 1 from the diff counts as dirty.
  When Git cannot answer, the flag is `false` and the hash is `unknown`.
- `BuildInfo::GetBuildId()` — `"<version>+<git hash>"`, with a `-dirty` suffix appended when
  `IsWorkingTreeDirty()` is true — the one string every bug report should be able to quote. Falls
  back to just the version when the hash is `"unknown"` (no dangling `+unknown` suffix).

**Where it shows up:**

- `Application::Run` logs `"[<AppName>] Build: <id>"` at startup for every app — editor, runtime,
  server.
- `game.manifest`'s `Game.EngineVersion` and `Game.BuildId` fields (`GameBuildPipeline::WriteGameManifest`)
  — the depot's own record of what it was packaged from.
- `OloRuntimeApp` logs the build id it read **from the manifest** (falling back to the running
  binary's own `BuildInfo` if an older manifest predates the `BuildId` field) — so a player running
  a build that was re-packaged without a matching engine rebuild still reports the identity that
  was actually shipped, not whatever happens to be linked into the exe.

This is enough to answer "which build is this bug report about" from a log line or the manifest
alone — no in-game overlay was added, since neither the acceptance criteria nor Drift's existing
UI called for one; the log line is the "readable at runtime" the issue asked for. A future debug
overlay can call `BuildInfo::GetBuildId()` directly if one is added later.

## Player settings

A shipped game opens **borderless fullscreen** at the desktop's resolution (#1759). Its player's
display, graphics, audio and interface choices live in one file per game and user, outside the
install directory: `%LOCALAPPDATA%\<Game.Name>\Settings.yaml` on Windows,
`$XDG_CONFIG_HOME/<Game.Name>/Settings.yaml` (or `~/.config/...`) elsewhere, where `<Game.Name>`
is the manifest's game name. [UserSettings.h](../../OloEngine/src/OloEngine/Core/UserSettings.h)
defines the file. `OloRuntime` reads it before the window exists, so the window opens in the
player's mode; an exclusive mode opens at the saved video mode, refresh rate included, or at the
desktop's mode when none is saved. It applies the quality preset, master volume and vertical sync. A game's front end
edits the settings and saves them; a change applies at the top of the next frame.

- No file is the first launch: the defaults, and the project's own quality tier (shown as Custom
  when the project changed any value of a named preset, so it reads back the same after a save and
  a player's pick of the named preset is that preset).
- A file that cannot be read (or not even looked up) is logged as an error and copied to
  `Settings.yaml.unreadable` (`.unreadable.2` and on when an earlier copy is there, never over
  it), and the game runs on the defaults. The file itself stays as it is until the next save
  replaces it; a launch before that reads it again and keeps one more copy. While no copy can be
  made, saving is refused, so the only copy is never replaced. Every save checks the file as it
  is then: one that became unreadable while the game ran is copied aside first. One bad value is reported and replaced by its default; the rest of the
  file is kept.
- `--windowed`, `--borderless` and `--fullscreen` (exclusive) choose the window mode for one
  session. Applying other settings in the game's menu saves the mode the flag overrode; a mode
  the player picks in Settings is saved from then on.

## Installer decision

**No installer.** Steam's client handles install, update, verify-integrity and uninstall for
every platform this project ships on (Windows depot today; Linux under Proton, or natively if
#892 lands that way). Adding NSIS/WiX/etc. would duplicate what Steam already does, diverge from
what a Steam player expects (a Steam game that pops its own installer is a known bad pattern), and
give this project a second update mechanism to keep in sync with the depot. This decision is
final for the Steam release; revisit only if a non-Steam distribution channel (itch.io, a direct
download) is added, at which point a self-contained zip of the depot folder is the more likely
answer than a traditional installer.

## steamcmd upload automation

`scripts/steam/` holds the upload tooling — **it is developer-run, not CI-run**, for the same
reason Steamworks credentials never reach this repo's SDK build (see
[build.md](build.md#steamworks-sdk-optional--you-must-obtain-it-yourself)): `steamcmd` login
normally requires interactive Steam Guard 2FA on first use per machine, this is a public repo, and
publish credentials are exactly the kind of secret that should never sit in a CI runner's
environment for a build system that also runs untrusted PR code.

```
scripts/steam/
├── templates/
│   ├── app_build.vdf.template     — Valve's app-build config, tokenised
│   └── depot_build.vdf.template   — Valve's depot-build config, tokenised
└── Publish-ToSteam.ps1            — renders the templates and (optionally) runs steamcmd
```

### The VDF templates

Standard Valve `app_build.vdf` / `depot_build.vdf` shape (see
[Steamworks: Build Scripts](https://partner.steamgames.com/doc/sdk/uploading#2)), with `{{TOKEN}}`
placeholders `Publish-ToSteam.ps1` substitutes at run time — committed so the app/depot
configuration is reviewable in a PR rather than hand-typed on someone's machine each release. Real
App/Depot IDs are **not** hardcoded in the templates: Drift doesn't have a published Steam App ID
yet, and hardcoding an ID that later turns out wrong is exactly the kind of mistake a template
should make impossible to skip past. Pass `-AppId` / `-DepotId` explicitly (or set
`STEAM_APP_ID` / `STEAM_DEPOT_ID`) every run.

The depot template excludes `*.pdb`, `*.ilk` and `steam_appid.txt` via `FileExclusion` entries —
belt-and-suspenders on top of the depot-layout decisions above, since `GameBuildPipeline` doesn't
produce the first two and `steam_appid.txt` is git-ignored, not pipeline-produced.

### `Publish-ToSteam.ps1`

```powershell
pwsh scripts/steam/Publish-ToSteam.ps1 `
    -BuildPath  "C:\Builds\Drift\Drift"     `   # a GameBuildPipeline output folder
    -AppId      480                         `   # your real Steam App ID (480 = Spacewar, dev-only)
    -DepotId    481                         `   # your real Depot ID
    -BetaBranch "beta"                      `   # NEVER omit — see the branch guard below
    -WhatIf                                     # render + validate only, never touches steamcmd
```

Parameters, and the environment variables that back the ones you'd otherwise retype every run:

| Parameter | Env fallback | Notes |
|---|---|---|
| `-BuildPath` | — | A `GameBuildPipeline` output folder (must contain `game.manifest`). |
| `-AppId` | `STEAM_APP_ID` | |
| `-DepotId` | `STEAM_DEPOT_ID` | |
| `-BetaBranch` | — | Required. See the guard below. |
| `-SteamUser` | `STEAM_BUILD_ACCOUNT` | The steamcmd login name — **not** the password. Only required past the `-WhatIf` gate — rendering and validating the VDFs needs no Steam credentials at all. |
| `-SteamCmdPath` | `STEAMCMD_PATH` | Path to `steamcmd.exe`; the developer installs this themselves, same pattern as `STEAMWORKS_SDK_ROOT`. Same "only required for a real run" rule as `-SteamUser`. |
| `-Description` | — | Optional build description shown in the Steamworks partner site. |
| `-WhatIf` | — | Renders and validates the VDFs (a REAL local file write, not suppressed) and prints them, then stops **before** invoking steamcmd. Always try this first. |
| `-Force` | — | Required in addition to `-BetaBranch public`/`-BetaBranch default` — see below. |

**The branch guard exists on purpose.** `-BetaBranch public` or `-BetaBranch default` (steamcmd's
name for the default/live branch) is refused unless `-Force` is also passed, with a loud warning
printed either way — publishing straight to what players are currently running should never be
the accidental result of a copy-pasted command. #894's own acceptance criterion is a **beta**
branch dry run for exactly this reason.

**Credentials.** `steamcmd`'s own login flow handles the password and 2FA prompt interactively;
the script never asks for, stores, or accepts a password — only the login *name*. After the first
successful interactive login on a machine, steamcmd caches a session so subsequent runs from that
same machine don't re-prompt. This mirrors the account-level, developer-supplied-credential
pattern documented for the Steamworks SDK itself.

Rendered VDFs are written to `scripts/steam/generated/` (git-ignored — they embed a real,
machine-local `contentroot` path).

## Doing a real publish

This session has no Steam partner credentials and, per `CLAUDE.md`, must never execute a real
`steamcmd` upload without explicit user confirmation even if it did. What's automated stops at
`-WhatIf`. To actually complete the issue's "one complete dry run to a Steam beta branch"
acceptance criterion, a human with Steamworks partner access needs to:

1. Build a real depot folder — open the project in `OloEditor`, use the Build Game panel
   (`GameBuildPipeline`) to produce `OutputDirectory/GameName/`.
2. Install `steamcmd` and set `STEAMCMD_PATH` (and `STEAM_BUILD_ACCOUNT`) — see Valve's
   [SteamCMD](https://developer.valvesoftware.com/wiki/SteamCMD) docs.
3. Run `Publish-ToSteam.ps1` with `-WhatIf` first and read the rendered VDFs.
4. Re-run without `-WhatIf`, targeting a **beta** branch (never `-BetaBranch public`/`default`
   without deliberately also passing `-Force`), against either:
   - App 480 (Spacewar) — free, needs no published app, proves the upload mechanics end to end but
     isn't a *real* app's depot, or
   - the project's actual (once created) Steam App/Depot ID, once Steam Direct is paid and an app
     page exists.
5. Verify the build landed on the Steamworks partner site (SteamPipe → Builds), then install it
   from the beta branch via the Steam client and confirm it launches.

Until a human does that, treat build identity, the depot layout doc and the upload scripts as
**done and reviewable**, and the actual dry-run execution as the one open item this PR cannot
close on its own.

## KESTREL playtest candidate

One command builds, packs and checks both ZIPs from the checked-out commit and puts them where the owner
plays, `D:/Playtest/KESTREL-<checkpoint>-<date>/` (`-Destination` names another folder):

```powershell
./scripts/steam/New-KestrelCandidate.ps1 -Checkpoint CP2 -HiddenDesktop
```

The folder then holds both ZIPs, the playtest unpacked in `Playtest/`, the `symbols/` that read a crash of this
build, and `READ-ME-FIRST.md`. The script writes the parts of that page that never change and marks the rest
with *TO WRITE*: what to try, what is new, what is not good yet. Give a finished page with `-Page`.

`-Checkout <folder>` builds another checkout with this one's scripts: a frozen checkpoint keeps its code and still
gets today's checks.

The script warns when the commit is not in `origin/master` as last fetched, and goes on: builds for the owner come from
master, but a branch can be packed to try the packing.

It needs a clean checkout, Python and an empty target on a drive that exists, and stops at the first problem. Nothing is copied before every check has passed, and a copy that fails is removed again: the
builders' own refusals (below), every texture of an imported material in the pack
(`check_asset_pack.py`), and `Test-KestrelPlaytest.ps1` and `Test-KestrelBenchmark.ps1` on the ZIPs. About
45 minutes with a warm compiler cache.

- **`-HiddenDesktop`** adds the launcher, save and load, menu round trip and First Descent checks on Vulkan and
  OpenGL. The game runs windowed on a Win32 desktop that is never switched to (`hidden_desktop.py`), so it does not
  disturb whoever uses the PC. The run ends itself if a window or the focus reaches the visible desktop. Claim
  the GPU first.
- **Not on a hidden desktop:** `-Settings`, the benchmark, full screen, a display mode or vertical sync. They need
  the word of the person at the PC.
- **Pictures of the packaged game** work there on Vulkan (`hidden_desktop.py --steps`). On OpenGL the window keeps showing
  its splash; take those from the windowless captures of `Kestrel-Tests`.

**The tests of a candidate** run on its exact commit, in Release, with [gtest_sweep.py](../../scripts/gtest_sweep.py) under a
correctness claim. With three processes on the RTX 4090 PC: KESTREL 3 minutes, Vulkan 3, OpenGL about 90. The candidate
script does not build them. Run all of this in the folder the candidate was built from, so in `-Checkout`'s folder if you gave
one, after the candidate script has configured it. A commit from before `gtest_sweep.py` needs that script's full path in this checkout.

```powershell
& {  # one block, so a build that fails or stands down ends all of it: the sweeps would test an older binary
foreach ($target in 'Kestrel-Tests', 'OloEngine-Tests') {
    pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command `
        "cmake --build build-cached --target $target --config Release --parallel 6" | Tee-Object -Variable said
    if ($LASTEXITCODE -ne 0) { throw "$target was not built: exit code $LASTEXITCODE." }
    if ($said -match '^\[build-lock\] superseded') { throw "$target was not built: a newer build is queued for this folder." }
}
$tests = 'build-cached/OloEngine/tests/Release/OloEngine-Tests.exe'
python scripts/gtest_sweep.py build-cached/GameModule/KestrelProject/Release/Kestrel-Tests.exe --out build-cached/sweep/kestrel
python scripts/gtest_sweep.py $tests --cwd OloEditor --out build-cached/sweep/vk --per-suite `
    --filter-file OloEngine/tests/vulkan_scene_filter.txt -- --olo-rhi=vulkan --olo-require-vulkan
python scripts/gtest_sweep.py $tests --cwd OloEditor --out build-cached/sweep/gl --single 'Vulkan|GpuPathTracerDevice' `
    --last 'Dog|Groom|Breed|Fox|Hair|Fur|Skin|Drift'
python scripts/gtest_sweep.py $tests --cwd OloEditor --out build-cached/sweep/again --workers 1 --failed build-cached/sweep/gl/results.json --repeat 3
}
```

A process that ends badly outside a case, for example in a suite's teardown, fails the sweep too. `--failed` cannot
repeat that: read the log named under `DONE`. *used no Vulkan* there is not a failure: with `--per-suite` a suite that needs no
device, or skips, runs alone, and `--olo-require-vulkan` fails the sweep only when no process used Vulkan.

What the CP1 night taught:

- **Look at the packaged game after Continue**, beside a new game. CP1's ground had lost its snow after every load,
  and no test and no launcher check saw it.
- **Keep the PC quiet during a sweep.** Tests with a 30 s limit fail beside a compile or a render and pass alone.
- **A fix changes the commit**, so editor and runtime are built and both ZIPs packed again: plan an hour.
- **A packed material tries the recorded source path first.** On the PC that cooked it a missing texture therefore looks fine.

### The steps by hand

Build a Windows Release editor and runtime with the KESTREL native module and C# enabled.
Run these commands from the repository root in an x64 Visual Studio developer shell.

```powershell
cmake --preset dev-cached -DOLO_GAME_PROJECT=KestrelProject -DOLO_WITH_CSHARP=ON -DOLO_WITH_STEAM=OFF
pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command 'cmake --build build-cached --config Release --target OloEditor OloRuntime --parallel 6'
$candidate = ./scripts/steam/Build-KestrelPlaytest.ps1 -OutputRoot ./build-cached/playtest
./scripts/steam/Test-KestrelPlaytest.ps1 -PackagePath $candidate -EvidenceDirectory ./build-cached/playtest-clean
./scripts/steam/Publish-ToSteam.ps1 -BuildPath $candidate -AppId 480 -DepotId 481 `
    -BetaBranch playtest -OutputDir ./build-cached/playtest-steam-preview -WhatIf
```

Before a candidate goes to the owner, a session that built none of its features plays the
[player stories](../../OloEditor/KestrelProject/docs/validation/player-stories.md) in the packaged game.
A *failed* story holds the delivery unless the owner takes the build as it is; an *unclear* one is named on its
`READ-ME-FIRST.md`. No script asks for the results yet: do it by hand.

Configure again after every commit before the Release build: the build ID and commit are
captured at configure time. The builder refuses a candidate whose manifest (written from the
editor's build identity) names a different commit than the checkout; `Test-KestrelPlaytest.ps1`
then refuses a packaged executable whose own build banner differs from the manifest. Use a fresh output root for a second cook of the same commit. The builder writes
`kestrel-<commit>/KESTREL/` using GameBuildPipeline. Keep `package-build.log` and `symbols/`
beside the game folder: `symbols/OloRuntime.pdb` is what reads a crash dump from this build, and the next build
overwrites the one under `bin/`.

The builder refuses, with the reason: a checkout with changed or new files, or one that moved during the cook; a
`-dirty` build ID; a cook that left content out (the log's *will not find*, *NOT in the pack* and *Failed to load
asset* warnings); a packaged executable of another build than the manifest names (it is started once, without a
window, to say its own build); a build without symbols; and `-OwnerZip` without `-IncludeVulkan`. If a cook warning is known to be
harmless, name it with `-AcceptCookWarning '<regex>'`; each accepted line is printed. The checks are in
`scripts/steam/KestrelPackage.psm1` and tested by `scripts/test_kestrel_package.py`.

A packaged game (Release or Dist) opens no console window. `KESTREL.exe --console` attaches one. **F3** and **F4** (the
engine's debug overlay and performance window) are off unless the game starts with `--debug-overlays`, and **F1** (the
engine's rebind panel) does nothing in KESTREL until #2083. A game in a folder it cannot write to says so and stops. The dry run uses placeholder App and Depot IDs.

The manually dispatched `release.yml` workflow cooks the same package and runs
the clean-profile check in a Windows Server container with the candidate
and test script mounted, then runs the software OpenGL launcher and credits check, the settings check (`-Settings`)
and the benchmark. Its evidence artifact contains the manifest, cook log,
clean launch log, software OpenGL logs and reports and Steam dry-run output. The package
stays on the runner.
The clean check mounts the cooked pack, opens the launcher scene, loads the
shipped C# assembly and asserts exit code 0. On a PC with graphics support, pass
`-Backend OpenGL` or `-Backend Vulkan` to exercise actual presentation and
the launcher script and verify the resulting local session report. That run starts
the launcher on its Credits page (`--playtest-credits`) and requires it to show every
entry of the packaged `Credits.yaml`, and requires the same content fingerprint in the
log, the launcher and the report. Headless verification opens no world, so it loads no
content and checks no fingerprint.

Two more graphical checks cover the front end (#1759). `-MenuRoundTrip` starts a new game four
times from the main menu, presses Esc in each, checks that the game's state digest changes while it runs and holds while the pause menu is open for longer than one tick of the clock (six real seconds at speed 1), and leaves through
**Return to main menu**. It fails unless every entry starts from the same state digest and
entity count, and the main menu has the same entity count each time: nothing may leak from
one game into the next. `-Settings` launches three times on one clean profile. The first launch
changes the window mode and size, vertical sync, the graphics preset, the master volume, the camera's
turning speed and its tilt direction, and applies them. It does not change the UI theme (its save is the
unit-tested `UserSettings::SaveInterface` path). The second must read the same values back and open
in them. The third starts from a corrupt `Settings.yaml` and must log the error, keep the file as
`Settings.yaml.unreadable` and open with the defaults. `-SaveLoad` starts a new game from the
main menu, lets it run, pauses it and quick-saves; a second launch chooses **Continue** and must
start from the same simulated second and state digest.

The launcher is KESTREL's code: it lives in the game module
(`OloEditor/KestrelProject/Source/Kestrel/Playtest/`) and `OloRuntime` runs it as the module's
[app shell](../guides/native-game-module.md#app-shell) whenever the start scene is
`Scenes/KestrelShell.olo`.

Every build is a playtest build and shows the frame rate until the player chooses otherwise. Configure a
release with `-DKESTREL_PLAYTEST_BUILD=OFF`.

Start `KESTREL.exe` from the installed game directory. It opens borderless fullscreen at the
desktop's resolution (the owner's CP1 decision on #1759) on the main menu. **New game** opens one
page: type the resort's name, or keep the offered *Resort 4*, and the number of its winter, or keep the offered snowy one (the
same number always brings the same weather; the pause menu shows it too), and press Enter. The game starts at 08:00 on
1 November 1950. The benchmark's start view opens on 1 January with the snow since October. Press **F5** in the game to
quick-save, or choose **Save** in the pause menu to give the save a name; both say on screen whether
it worked. **Continue** stands first once there is a save, and loads the newest one this build can
read. **Load** lists the resorts in the installation's `Saves` folder, each with its date, lifts and time
played. A resort opens the list of its saves: it says why one cannot be loaded, deletes one after a
question, and keeps the menu open if a
restore fails. Which file a save goes to:
[save-and-resume.md](../../OloEditor/KestrelProject/docs/validation/save-and-resume.md#which-file-a-save-goes-to).

**Settings** has five tabs: Graphics (preset and options), Display (borderless fullscreen,
windowed or exclusive fullscreen, the window size or video mode, and vertical sync), Audio
(master volume), Controls (how fast and which way the right mouse button turns the camera, and the
key reference; rebinding is #2083) and Interface (the UI theme, and
the frame rate in the lower left corner: off, FPS, or FPS with frame time; **F3** switches it in the game).
The menus are drawn in the chosen theme and work with the mouse, a gamepad (D-pad or left stick, A to
choose, B to go back) or the keyboard (Up, Down or Tab to move, Enter or Space to choose, Left and
Right to change a value, Page Up and Page Down to scroll a long page such as Controls). **Apply** takes effect at once and saves the choice per user in
`%LOCALAPPDATA%\KESTREL\Settings.yaml` ([UserSettings.h](../../OloEngine/src/OloEngine/Core/UserSettings.h)). Game scripts read and write the UI theme
through the engine's C# `PlayerSettings` (`UiTheme`, `SaveUiTheme`, which saves the theme alone, and
`Revision`).
A settings file that cannot be read is logged and kept as `Settings.yaml.unreadable`, the game runs
on the defaults until a save replaces the file, and the Settings screen says so; it also says when the window refused a display
mode (the choice stays saved for the next launch) and keeps **Apply** available after a failed
save. A window the player resized by hand keeps its size until another size or mode is chosen. `--windowed`, `--borderless` and `--fullscreen`
choose the window mode for one session.

**Esc** in the game closes the open panel or cancels the tool first. With nothing open it pauses the
game, simulation and clock included, on a menu with **Resume**, **Save**, **Settings**, **Picture mode**, **Hide the interface**,
**Keys and mouse**, **Return to main menu** and **Quit to desktop**. Returning to the main menu releases the
game's scene, so the next game starts from its file without a restart; if the main menu cannot be opened, the game stays
paused behind the menu with the error on it. **Credits** displays every entry of
`Assets/Credits/Credits.yaml` word for word: the Copernicus GLO-30 terrain notice and
disclaimer, and the GeoSphere Austria climate notices, each with its source and licence URL.
The main menu's footer shows the build ID, the commit and the content fingerprint of the
running world; the log carries the same fingerprint on its `[GameContent]` and
`[Playtest] Content fingerprint:` lines.

**F9** in the game, or the entry in the pause menu, opens
[picture mode](../guides/kestrel-picture-mode.md). Its pictures go to a `KESTREL` folder in the player's
own Pictures. **F10** hides everything over the running game, for a recording with another program; **F10** or
**Esc** brings it back.

Choose **Feedback (F8)** in the launcher or press **F8** in the game. The
[playtest feedback guide](../guides/playtest-feedback.md) covers attachment review, local queueing
and synthetic verification with the private HTTPS fixture.

**Benchmark** checks Vulkan capabilities, measures the start view in
KestrelStart, then runs the busiest-view tour in KestrelStress. Run
`scripts/steam/Build-KestrelBenchmark.ps1 -OutputRoot <fresh-folder>` on the build PC.
The ZIP beside the staged KESTREL directory contains a README and one command,
`RunBenchmark.cmd`. Extract it to a writable folder first and double-click it. The command uses
OpenGL for the optional Windows comparison, runs both views, prints the report path, copies the
report next to itself and waits for a key (`/nopause` ends at once, for scripts).
A benchmark always runs with the High preset and vertical sync off, whatever the saved settings
are, and the menu's benchmark gives the player's settings back afterwards. Both entry points use a borderless 1920×1080 window for
both views and reject a framebuffer size change. The menu restores the launcher
window afterward and shows the absolute report path. Choose **Open folder**
to select the report in Explorer. The path also appears in OloEngine.log.
No upload is involved.
Give the ZIP as `-Archive` to `scripts/steam/Test-KestrelBenchmark.ps1` with
`-EvidenceDirectory <fresh-folder>` and `-Backend OpenGL` to check the actual command
in an isolated profile. Use `-Backend Headless` for the package-only check.
Run the [same tour and settings](../analysis/kestrel-performance-budget.md)
on the Radeon before comparing. Follow the [shared GPU timing window](../process/task-loop.md#2c-claim-the-gpu-box-before-you-measure-on-it)
for measurements on the development machine (the owner's PC); a benchmark dispatched to the
olo-ci server follows the server's rules in the same section instead.

On normal exit, the launcher writes one session report under
`%LOCALAPPDATA%/KESTREL/PlaytestReports`. A completed benchmark writes its own
schema 3 report with the device probe and separate `startView` and `busiestView`
sections. Each has 12 warm-up frames, 300 measured frames, its own frame-time
percentiles and a separate VRAM peak. Only the busiest view runs the stress fixture.
The scripted benchmark writes just that file. Frame times are wall-clock render-frame intervals.
The report names the build and the computer (`machine`: processor, logical processors, physical
RAM and Windows version). `play` has the frame times of the frames that were played, without
menus, loading, the pause menu and a benchmark, each counted as a second at most (a minimized game was not played), and how many seconds and stretches of them were under
30 frames a second; the frame times beside it count every frame since the start. `graphics` holds
the options the player can turn individually, as the preset can be `Custom`. `slowStretches` holds one line for each of
the 40 longest stretches of a second or more under 30 frames a second: how long, the speed states, the
steps, the camera, the weather, the open tools and panels, and where the processor time went. Steps and processor times are per frame over the frames that were measured (once a stretch goes on that is every frame), "30 of 40 frames". The log has
all of them (`[Playtest] Slow:`). The report records the last observed framebuffer resolution, preset and `vsync`, the
renderer-tracked peak VRAM (an allocation estimate on OpenGL), and
`peakProcessLifetimeRamBytes`, the maximum RAM working set since process startup.
Unavailable readings are
JSON `null`. `contentFingerprint` is the running world's content fingerprint and
`simulationSpeed` the clock's speed. For the tour, `population` is the minimum
active census over 300 frames after 12 warm-up frames. Session reports keep
population unavailable. Reports stay on the PC.

### What the log says about a playtest

`OloEngine.log` in the game's folder is the log of the newest run. Those of the nine runs before it
are in `Logs/` beside it, named after the time they ended. The first line has the date. A line is
`KESTREL:` when the game wrote it and `OloEngine:` when the engine did.

Lines that start with `[Play]` tell the game that was played, each with the game's own date:

- what the player did, by name: built, opened, closed, renamed, demolished, priced, borrowed,
  researched, folded or showed the goals, and the speed; and a command that was refused when its
  turn came;
- each goal step reached (and when all are done), the first guest and the first ride;
- once a minute of play: speed, cash, lifts, runs, buildings, guests and frame rate;
- every day with guests (including days that pass inside one frame): how many came, rode and paid
  (day passes, season passes, food, other income and operating costs), why they went home and what
  they complained about; and every day in the season without guests, with the reason.

`PlayLog.cpp` writes them. A new command appears under its own name until it gets words there. The
file leaves out trace messages; start the game with `--log-trace` to have them.
