# Clang-tidy

Read the **Clang-tidy changed lines** annotations on C and C++ pull requests.
The job reports warnings on added or modified lines and links each warning to
its file, line and column. The `clang-tidy` Actions artifact contains the full
diagnostic log and resolved configuration. If the summary says analysis was
incomplete, look for compiler errors or a tool failure in the log.

The Linux job uses the pinned Clang release from the shared Linux setup and
exports CMake's compilation database with PCH and unity builds disabled.
Implementation files without a compile command are skipped. Changed headers
use a compile command inferred by Clang. If a header or `.inl` fragment needs
macros or types from its includer, clang-tidy may fail to parse it in isolation.
Run clang-tidy on a translation unit that includes the fragment to check it locally.

## Run locally

On Windows, set up the [usual build prerequisites](../ops/build.md) and use
the LLVM installation's `clang-tidy` and `run-clang-tidy`.

```powershell
cmake --preset dev-cached
pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command 'cmake --build build-cached --target glad --config Debug --parallel 2'
clang-tidy --verify-config
clang-tidy -p build-cached OloEngine/src/OloEngine/Core/UUID.cpp
```

For an audit across first-party translation units in that compilation database,
run LLVM's helper with a source filter from the repository root.

```powershell
$repo = [regex]::Escape((Get-Location).Path)
$sources = '[/\\](OloEngine[/\\](src|tests)|(OloEditor|OloRuntime|OloServer|OloCtl|OloEngine-LuaScriptCore|OloEngine-VolumeCook)[/\\]src|tools[/\\][^/\\]+)[/\\]'
python 'C:/Program Files/LLVM/bin/run-clang-tidy' -p build-cached -j 4 -source-filter "^$repo$sources"
```

LLVM 23.1.0 on Windows can miss warnings when the diff script passes a
forward-slash path that Clang reports with backslashes. Use the compilation
database commands above for local Windows verification.

Keep warnings report-only while tuning false positives. Document any disabled
check in [the root configuration](../../.clang-tidy) and use a narrow
`NOLINT(check-name)` with a reason when the exception applies to one call site.
