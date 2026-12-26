include(CMakePrintHelpers)
include(CheckIPOSupported)

project(OloEngine
        VERSION 0.0.1
        LANGUAGES CXX)

# Externally provided content
add_subdirectory(vendor)

# The two deps below stay on CPM rather than moving to the vcpkg manifest (#773);
# vendor/CMakeLists.txt's header comment carries the full exception list. In short:
# both are header-only, so a binary cache buys nothing but an avoided clone, while
# sol2's registry port is an older release carrying a Lua-5.5 patch and this engine's
# SOL_ALL_INTEGER_VALUES_FIT u64 contract (issue #643, see below) is load-bearing;
# choc has no port at all.
#
# Pinned to fixed commits for reproducible builds (#294); see the rationale in
# vendor/CMakeLists.txt. GIT_SHALLOW must be FALSE for a commit-SHA pin.
# Sol2 - for Lua scripting
CPMAddPackage(NAME sol2
  GIT_REPOSITORY https://github.com/ThePhD/sol2.git
  GIT_TAG c1f95a773c6f8f4fde8ca3efe872e7286afe4444  # develop @ 2026-06-05
  GIT_SHALLOW FALSE
  DOWNLOAD_ONLY YES)
if(sol2_ADDED)
  add_library(sol2 INTERFACE IMPORTED)
  target_include_directories(sol2 SYSTEM INTERFACE ${sol2_SOURCE_DIR}/include)
  target_link_libraries(sol2 INTERFACE lua)
endif()

# CHOC - for SoundGraph audio processing (Value system, FIFOs, real-time utilities)
CPMAddPackage(NAME choc
  GIT_REPOSITORY https://github.com/Tracktion/choc.git
  GIT_TAG 5685fb59db9e60d31a35df7bff0ce7967beaaf25  # main @ 2026-06-05
  GIT_SHALLOW FALSE
  DOWNLOAD_ONLY YES)
if(choc_ADDED)
  add_library(choc INTERFACE IMPORTED)
  target_include_directories(choc SYSTEM INTERFACE ${choc_SOURCE_DIR})
endif()

# nlohmann/json now comes from the vcpkg manifest (same 3.12.0, same
# nlohmann_json::nlohmann_json target name) — see vendor/CMakeLists.txt.

# Main targets built by this project
add_subdirectory(src)
if(BUILD_TESTS)
	add_subdirectory(tests)
	set_target_properties(OloEngine-Tests PROPERTIES FOLDER "Test")
endif()

# Fuzz harnesses (Layer 11 / §11) — Clang only, opt-in via OLO_ENABLE_FUZZING.
add_subdirectory(tests/Fuzzing)

# Vulkan SDK
if(MSVC)
	find_package(Vulkan REQUIRED COMPONENTS glslc glslang SPIRV-Tools)
else()
	# On Linux with system packages, glslang sub-libraries (OGLCompiler etc.)
	# may not match what CMake's FindVulkan expects. Find the core Vulkan
	# library via find_package and locate glslang/SPIRV-Tools manually.
	find_package(Vulkan REQUIRED)
endif()

# Configure the OloEngine target using our common properties
olo_set_output_directories(OloEngine)
olo_enable_lto(OloEngine)
olo_enable_pch(OloEngine src/OloEnginePCH.h)
olo_set_compiler_options(OloEngine)

if(CMAKE_CXX_COMPILER_ID MATCHES "^(Clang|AppleClang)$")
	foreach(_olo_part IN LISTS OLO_ENGINE_LIBRARY_PARTS)
		target_compile_options(${_olo_part} PRIVATE -Wthread-safety)
	endforeach()
	if(BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
		include("${CMAKE_SOURCE_DIR}/cmake/CheckThreadSafety.cmake")
	endif()
endif()

# Propagate C++23 as a transitive requirement so anything that links OloEngine
# (apps, tests, scripting bindings) inherits the standard rather than relying
# on the global CMAKE_CXX_STANDARD=23. Belt-and-braces with the global setting.
target_compile_features(OloEngine PUBLIC cxx_std_23)

# UE5.7-ported code (Containers/, Templates/, Serialization/, HAL/) triggers
# warnings that don't apply to our codebase.  PUBLIC so consumers that
# transitively include these headers (Scene.h -> Map.h, etc.) also compile
# without noise.  Revisit as UE-ported code is cleaned up or replaced.
if(NOT MSVC)
	target_compile_options(OloEngine PUBLIC
		-Wno-undef              # #if MACRO without prior #define (UE convention)
		-Wno-pedantic           # Zero-size arrays, anonymous structs
		-Wno-shadow             # Constructor params shadowing members
		$<$<CXX_COMPILER_ID:GNU>:-Wno-changes-meaning>  # GCC name lookup differs in class scope
		-Wno-unused-function    # Static helpers in UE trait headers
		-Wno-unknown-pragmas    # MSVC-specific #pragma warning push/pop
		-Wno-ignored-qualifiers # const on return-by-value (UE accessor pattern)
		-Wno-unused-local-typedefs  # Type aliases used only in static_assert (UE Tuple.h)
	)
endif()

# Unity Build: combines multiple .cpp files per translation unit for faster compilation
if(OLO_ENABLE_UNITY_BUILD)
    set_target_properties(OloEngine PROPERTIES
        UNITY_BUILD ON
        UNITY_BUILD_BATCH_SIZE 16
    )
endif()

# Additional engine-specific compile definitions
target_compile_definitions(OloEngine PRIVATE
						_CRT_SECURE_NO_WARNINGS
						GLFW_INCLUDE_NONE
						IMGUI_DEFINE_MATH_OPERATORS
						YAML_CPP_STATIC_DEFINE
						OLO_ENGINE_VERSION="${CMAKE_PROJECT_VERSION}"
)
# Ordinary source edits and commits do not trigger CMake regeneration. Refresh
# Git state before compiling the engine, including on incremental builds. Each
# configuration owns its header so simultaneous Debug and Release builds are
# independent. The script preserves the mtime when the identity is unchanged.
set(_olo_git_header "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/OloBuildGit.h")
set(_olo_git_script "${CMAKE_SOURCE_DIR}/cmake/BuildIdentity.cmake")

# clang-tidy reads the compile database without building OloEngine. Seed the
# header for those readers too, including single-config trees with no build type.
function(olo_seed_build_identity config)
    string(REPLACE "$<CONFIG>" "${config}" _olo_header "${_olo_git_header}")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
                    "-DOUTPUT=${_olo_header}" -P "${_olo_git_script}"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        COMMAND_ERROR_IS_FATAL ANY)
endfunction()
if(CMAKE_CONFIGURATION_TYPES)
    foreach(_olo_config IN LISTS CMAKE_CONFIGURATION_TYPES)
        olo_seed_build_identity("${_olo_config}")
    endforeach()
else()
    olo_seed_build_identity("${CMAKE_BUILD_TYPE}")
endif()

add_custom_target(OloBuildIdentity
    COMMAND "${CMAKE_COMMAND}" "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}" "-DOUTPUT=${_olo_git_header}"
            -P "${_olo_git_script}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    BYPRODUCTS "${_olo_git_header}"
    VERBATIM)
add_dependencies(OloEngine OloBuildIdentity)

# Keep the timestamp and Git header private to BuildInfo.cpp. Per-source
# definitions also exclude it from unity batches, preserving other cache hits.
# The engine target is created in src/, where the source property must apply.
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/OloEngine/Core/BuildInfo.cpp
    DIRECTORY src
    PROPERTIES
    COMPILE_DEFINITIONS "OLO_BUILD_GIT_HEADER=\"${_olo_git_header}\";OLO_BUILD_TIMESTAMP=\"${OLO_BUILD_TIMESTAMP}\""
)

# EnTT's type_index family counter is a plain integer unless ENTT_USE_ATOMIC is
# defined; gameplay systems marked Parallelizable (issue #453) first-touch
# component types from worker tasks, and a racing non-atomic counter can hand two
# types the same id — corrupting every registry's pool mapping process-wide (the
# entt "Unexpected type" assert). PUBLIC: every TU that includes entt.hpp must
# agree on ENTT_MAYBE_ATOMIC or the inline definitions violate ODR.
target_compile_definitions(OloEngine PUBLIC ENTT_USE_ATOMIC)
# Entity UUIDs and AssetHandles are full-range u64s, and the Lua bindings pass
# them across the sol2 boundary as numbers. Lua 5.4's lua_Integer is SIGNED
# 64-bit, so under SOL_ALL_SAFETIES_ON sol2 refuses to push any u64 above
# INT64_MAX ("integer value will be misrepresented in lua") — which is roughly
# half of all randomly generated UUIDs. That made every Lua binding returning or
# accepting a real runtime UUID throw; it went unnoticed only because the sandbox
# scenes use small hand-authored UUIDs, and issue #643 made it unavoidable
# (every script spawn mints a fresh random UUID).
#
# This flag tells sol2 that u64 and lua_Integer are the same width with unique
# object representations, so it may bit-cast between them instead of range-
# checking. The round trip is lossless (push static_casts to lua_Integer, get
# static_casts back); the only visible effect is that a script printing an id
# with the top bit set sees a negative number. Identity, equality and table-key
# use are unaffected.
#
# PUBLIC, and set here rather than per-TU, for the same ODR reason as
# ENTT_USE_ATOMIC above: it changes the behaviour of sol2's inline push/check
# helpers, so every TU that includes sol.hpp must agree.
target_compile_definitions(OloEngine PUBLIC SOL_ALL_INTEGER_VALUES_FIT=1)
olo_set_common_definitions(OloEngine)

# The Vulkan SDK's include tree, resolved independently of find_package(Vulkan).
#
# WHY THIS IS NEEDED (issue #773): with vulkan-headers installed by vcpkg, the vcpkg
# toolchain redirects find_package(Vulkan) at the PORT, so Vulkan_INCLUDE_DIRS now
# points into vcpkg_installed/ instead of the SDK. For <vulkan/*.h> that is exactly
# what we want — it is how the pinned 1.4.357 headers win. But the SDK's include tree
# is ALSO where the shader toolchain's headers live (spirv_cross/, shaderc/,
# glslang/), and those are not vcpkg packages here, so they silently stopped
# resolving: 71 × "Cannot open include file: 'spirv_cross/spirv_cross.hpp'".
#
# Listed AFTER the pinned headers below so it can never win the <vulkan/vulkan_core.h>
# lookup. Windows layout is Include/, Linux is include/.
# The pinned Vulkan headers, gated with a plain if() rather than a generator
# expression: INTERFACE_INCLUDE_DIRECTORIES is a LIST, and
# $<$<BOOL:..>:${list}> collapses it into a single semicolon-joined entry that
# resolves to no real directory. An if() preserves multi-entry lists.
set(OLO_VULKAN_PINNED_INCLUDE_DIRS "")
if(OLO_WITH_VULKAN)
	set(OLO_VULKAN_PINNED_INCLUDE_DIRS "${OLO_VULKAN_HEADERS_INCLUDE_DIR}")
endif()

# NOTE the SDK include dir below is deliberately NOT gated on OLO_WITH_VULKAN: that
# option selects the Vulkan RHI *backend*, while the SDK include tree is also where
# the SHADER toolchain lives (spirv_cross/, shaderc/, glslang/), which every build
# needs regardless of the backend.
set(OLO_VULKAN_SDK_INCLUDE_DIR "")
if(DEFINED ENV{VULKAN_SDK})
	foreach(_olo_sdk_inc "$ENV{VULKAN_SDK}/Include" "$ENV{VULKAN_SDK}/include")
		if(IS_DIRECTORY "${_olo_sdk_inc}")
			set(OLO_VULKAN_SDK_INCLUDE_DIR "${_olo_sdk_inc}")
			break()
		endif()
	endforeach()
endif()

# A STAGED SHADER TOOLCHAIN — one prefix that supplies shaderc's HEADERS AND ITS
# LIBRARY, and nothing else (issue #1139, ADR 0011 amendment (97)).
#
# WHY A SEPARATE PREFIX AND NOT JUST $VULKAN_SDK. Ubuntu 24.04's libshaderc-dev
# is 2023.8 and cannot compile GL_EXT_descriptor_heap, so the hosted Linux CI
# arm needs a newer one — but pointing those jobs at a full LunarG SDK is the
# trap #1009 already sprang: the SDK's include tree ALSO carries spirv_cross/,
# it wins the <spirv_cross/spirv_cross.hpp> lookup over apt's, and the resulting
# header/library skew SEGVs under TSan while destroying its own containers. The
# whole point of this variable is a prefix that CANNOT do that, and the check
# below makes it structural rather than a promise: a root carrying spirv_cross
# headers is refused by name.
#
# Ignored on MSVC, where the SDK supplies headers and libraries as one matched
# set and there is nothing to skew.
set(OLO_SHADERC_ROOT "" CACHE PATH
	"Prefix supplying shaderc's headers and library (include/shaderc, lib/libshaderc_shared.so). \
Leave empty to take shaderc from the system. Must NOT carry spirv_cross headers — see issue #1139.")
set(OLO_SHADERC_STAGED_INCLUDE_DIR "")
if(OLO_SHADERC_ROOT AND NOT MSVC)
	if(NOT EXISTS "${OLO_SHADERC_ROOT}/include/shaderc/shaderc.hpp")
		message(FATAL_ERROR
			"OLO_SHADERC_ROOT='${OLO_SHADERC_ROOT}' has no include/shaderc/shaderc.hpp. "
			"It must be a prefix that supplies shaderc's headers AND its library; see "
			".github/actions/setup-shaderc-linux.")
	endif()
	if(EXISTS "${OLO_SHADERC_ROOT}/include/spirv_cross")
		message(FATAL_ERROR
			"OLO_SHADERC_ROOT='${OLO_SHADERC_ROOT}' carries spirv_cross headers. Admitting them would "
			"put SPIRV-Cross headers from one build in front of the SPIRV-Cross LIBRARY this engine "
			"links from another — the header/library skew that SEGVs under TSan (issue #1009, recorded "
			"in .github/actions/setup-linux-build). Stage a shaderc-only prefix instead.")
	endif()
	set(OLO_SHADERC_STAGED_INCLUDE_DIR "${OLO_SHADERC_ROOT}/include")
	# A staged root REPLACES the SDK include tree rather than joining it: two
	# prefixes both offering shaderc/ is the same skew one directory up.
	set(OLO_VULKAN_SDK_INCLUDE_DIR "")
endif()

# ...AND ITS OTHER HALF. Whoever compiles decides what the reflector must
# understand, so a staged shaderc that is newer than the system SPIRV-Cross is
# not a fix, it is the same skew one step later — measured: with shaderc v2026.3
# staged and Ubuntu's SPIRV-Cross 2021.01.15 left in place, every production
# shader COMPILED and `ShaderStageContract` then threw
# `Currently no block to insert opcode.` out of SPIRV-Cross's spirv_parser.cpp
# on the SPIR-V 1.6 it had just produced. The engine reflects every module it
# compiles (VulkanShaderReflection), so this is not a test-only property.
set(OLO_SPIRV_CROSS_ROOT "" CACHE PATH
	"Prefix supplying SPIRV-Cross's headers and archives (include/spirv_cross, lib/libspirv-cross-*.a). \
Leave empty to take SPIRV-Cross from the system. Pair it with OLO_SHADERC_ROOT — see issue #1139.")
set(OLO_SPIRV_CROSS_STAGED_INCLUDE_DIR "")
if(OLO_SPIRV_CROSS_ROOT AND NOT MSVC)
	if(NOT EXISTS "${OLO_SPIRV_CROSS_ROOT}/include/spirv_cross/spirv_cross.hpp")
		message(FATAL_ERROR
			"OLO_SPIRV_CROSS_ROOT='${OLO_SPIRV_CROSS_ROOT}' has no include/spirv_cross/spirv_cross.hpp. "
			"It must be a prefix that supplies SPIRV-Cross's headers AND its archives; see "
			".github/actions/setup-shader-toolchain-linux.")
	endif()
	set(OLO_SPIRV_CROSS_STAGED_INCLUDE_DIR "${OLO_SPIRV_CROSS_ROOT}/include")
endif()

# Only the dependencies still fetched in-tree need an explicit include directory —
# everything vcpkg provides carries its own through its IMPORTED target (issue #773).
target_include_directories(OloEngine PUBLIC
	src
	${filewatch_SOURCE_DIR}
	${pl_mpeg_SOURCE_DIR}
	${lua_SOURCE_DIR}
	${imgui_SOURCE_DIR}
	${imgui_SOURCE_DIR}/backends
	${imgui_SOURCE_DIR}/examples
	${imguizmo_SOURCE_DIR}
	${sol2_SOURCE_DIR}/include
	mono/include
	# The pinned Vulkan 1.4.357 headers (#691 Phase 4) must come BEFORE the installed
	# SDK's include dir on the next line — /I order decides which <vulkan/vulkan_core.h>
	# the Vulkan backend compiles against, and an older installed SDK would otherwise
	# break the pinned VK_EXT_descriptor_heap declarations (backstopped by the
	# static_assert on VK_HEADER_VERSION in VulkanContext.cpp).
	#
	# This has to be spelled out rather than left to Vulkan::Headers' own interface:
	# a target's OWN include directories are emitted ahead of any inherited from
	# linked targets, so relying on propagation would put the pinned headers AFTER
	# ${Vulkan_INCLUDE_DIRS} and let the installed SDK win.
	#
	# The path vendor/CMakeLists.txt hands over is a PRIVATE STAGED COPY of the
	# headers, not the vcpkg include root. Pointing at the root cannot work: every
	# vcpkg imported target contributes that same directory marked SYSTEM, CMake
	# dedupes the two and keeps the SYSTEM one, and MSVC searches all /I before any
	# -external:I -- so the entry below would vanish from the /I list entirely and
	# the SDK would win regardless of order. See trap 8 in
	# docs/agent-rules/vcpkg-dependency-management.md.
	${OLO_VULKAN_PINNED_INCLUDE_DIRS}
	# The staged shader toolchain, when one was given. Ahead of the SDK tree and
	# of the implicit system directories so its shaderc/ wins; it carries nothing
	# else (enforced above), so nothing else moves.
	${OLO_SHADERC_STAGED_INCLUDE_DIR}
	${OLO_SPIRV_CROSS_STAGED_INCLUDE_DIR}
	${OLO_VULKAN_SDK_INCLUDE_DIR}
	${Vulkan_INCLUDE_DIRS}
)

# Cross-platform link libraries. Namespaced targets come from vcpkg IMPORTED
# packages (issue #773); the bare names are the deps still built in-tree
# (OloEngine/vendor/CMakeLists.txt) plus sol2/choc declared above.
target_link_libraries(OloEngine
	assimp::assimp
	atomic_queue::atomic_queue
	bc7enc
	bcdec
	box2d::box2d
	choc
	EnTT::EnTT
	glad
	glfw
	glm::glm
	imgui
	imguizmo
	Jolt::Jolt
	meshoptimizer::meshoptimizer
	miniaudio
	nlohmann_json::nlohmann_json
	RecastNavigation::Recast
	RecastNavigation::Detour
	RecastNavigation::DetourCrowd
	sol2
	spdlog::spdlog
	stb_image
	xatlas
	yaml-cpp::yaml-cpp
	GameNetworkingSockets::GameNetworkingSockets_s
	ZLIB::ZLIB
)

# The reporter's transport is the only engine translation unit using httplib.
# Keep its socket and TLS configuration local while linking the static dependency.
target_link_libraries(OloEngine "$<LINK_ONLY:httplib::httplib>")
set_property(SOURCE src/OloEngine/Feedback/FeedbackClient.cpp TARGET_DIRECTORY OloEngine APPEND
	PROPERTY COMPILE_DEFINITIONS "$<TARGET_PROPERTY:httplib::httplib,INTERFACE_COMPILE_DEFINITIONS>")
set_property(SOURCE src/OloEngine/Feedback/FeedbackClient.cpp TARGET_DIRECTORY OloEngine APPEND
	PROPERTY INCLUDE_DIRECTORIES "$<TARGET_PROPERTY:httplib::httplib,INTERFACE_INCLUDE_DIRECTORIES>")

# Deliberately NOT linked: Vulkan::Vulkan (vulkan-1.lib). volk's contract is that
# vulkan-1 is never statically linked — the loader is dlopen'd at runtime. Worse
# than redundant, the import lib is actively harmful here: its function THUNKS
# share names with volk's function-pointer globals, and under this project's
# /FORCE:MULTIPLE link (the assimp/MaterialX pugixml collision workaround) the
# linker silently resolved volk-style data references to thunk code bytes —
# every Vulkan call then jumped through garbage (#691 Phase 4). The SDK include
# dir the shaderc toolchain needs still arrives via ${Vulkan_INCLUDE_DIRS} in
# target_include_directories above; the glslang/SPIRV libs are linked separately
# below. find_package(Vulkan) stays for exactly those two purposes.

# FFmpeg video backend (optional). vendor/ffmpeg.cmake defines the `ffmpeg` INTERFACE
# target (includes + import libs) and builds FFmpeg from source when OLO_VIDEO_FFMPEG=ON;
# the compile def flips on FFmpegBackend.cpp so VideoDecoder can decode H.264/MP4/etc.
if(TARGET ffmpeg)
	target_link_libraries(OloEngine ffmpeg)
	target_compile_definitions(OloEngine PUBLIC OLO_VIDEO_FFMPEG=1)
endif()

# Vulkan RHI backend (#691 Phase 4), gated on OLO_WITH_VULKAN (root CMakeLists).
# The Platform/Vulkan/*.cpp sources are ALWAYS listed (src/CMakeLists.txt) and self-guard
# on this macro, compiling to empty TUs when OFF — the same convention as the OLO_WITH_*
# import formats. PUBLIC (both-branches form, like OLO_ENABLE_CSHARP_SCRIPTING): the
# runtime backend-selection code and the test target's SKIP logic both branch on it, so
# every TU must agree on its value. `volk` propagates the vendored 1.4.357 Vulkan-Headers
# include dir (deliberately shadowing the installed SDK's — see vendor/CMakeLists.txt);
# `vma` is the header-only VulkanMemoryAllocator.
if(OLO_WITH_VULKAN)
	target_link_libraries(OloEngine volk::volk GPUOpen::VulkanMemoryAllocator)
	target_compile_definitions(OloEngine PUBLIC OLO_WITH_VULKAN=1)
else()
	target_compile_definitions(OloEngine PUBLIC OLO_WITH_VULKAN=0)
endif()

# Nsight Aftermath (issue #1198). The SDK is DETECTED in cmake/Aftermath.cmake, included from the
# root above every add_subdirectory() — see that file for why the detection cannot live here.
# This block only consumes what it resolved.
if(OLO_AFTERMATH_FOUND)
	# The Platform/Vulkan sources live in the OloEngineRenderer archive, not in OloEngine itself
	# (the three-way split above), so the include dir has to reach every part or the TU that
	# includes the SDK cannot find it.
	foreach(aftermathPart OloEngine OloEngineRenderer OloEngineContent)
		target_include_directories(${aftermathPart} PRIVATE "${OLO_AFTERMATH_ROOT}/include")
	endforeach()
	target_link_libraries(OloEngine "${OLO_AFTERMATH_ROOT}/lib/x64/GFSDK_Aftermath_Lib.x64.lib")
	target_compile_definitions(OloEngine PUBLIC OLO_WITH_AFTERMATH=1)
else()
	target_compile_definitions(OloEngine PUBLIC OLO_WITH_AFTERMATH=0)
endif()

# FSR2 temporal upscaler (#684), gated on OLO_WITH_FSR2 (cmake/fsr2.cmake, which
# forces it OFF on any non-Windows host — see the WHY IT IS WINDOWS-ONLY note there).
# Platform/OpenGL/OpenGLTemporalUpscaler.cpp is ALWAYS listed (src/CMakeLists.txt) and
# self-guards on this macro, compiling to a "not supported on this build" stub when OFF.
# PUBLIC for the same reason as OLO_WITH_VULKAN: the test target's SKIP logic branches on
# it, so every TU must agree on its value.
if(OLO_WITH_FSR2 AND TARGET ffx_fsr2_gl)
	target_link_libraries(OloEngine ffx_fsr2_gl)
	target_compile_definitions(OloEngine PUBLIC OLO_WITH_FSR2=1)
else()
	target_compile_definitions(OloEngine PUBLIC OLO_WITH_FSR2=0)
endif()

# Steamworks platform integration (#644), gated on OLO_WITH_STEAM (root CMakeLists).
# The Platform/Steam/*.cpp sources are ALWAYS listed (src/CMakeLists.txt) and self-guard on the
# macro, compiling to empty TUs when OFF — the same convention as OLO_WITH_VULKAN above and the
# OLO_WITH_* import formats.
#
# Only the TARGET WIRING lives here. Resolving the SDK paths themselves
# (OLO_STEAM_{SDK_ROOT,INCLUDE_DIR,IMPORT_LIB,RUNTIME_DLL}) moved to cmake/Steamworks.cmake,
# included from the root CMakeLists ABOVE every add_subdirectory() — because those variables are
# consumed by subdirectories, and this file adds tests/ near its top, long before this line.
# See issue #828 and that file's header comment; do not move the resolution back down here.
if(OLO_WITH_STEAM AND NOT OLO_WITH_STEAM_STUB_SDK)
	# steam_api64.lib is an IMPORT LIBRARY for a DLL, not a static lib — it carries no CRT of its
	# own, so it links cleanly against this project's x64-windows-static-md triplet. The
	# CRT-triplet mismatch that docs/agent-rules/vcpkg-dependency-management.md calls out as
	# silent heap corruption does NOT apply here; don't spend time hunting it.
	# PRIVATE, not PUBLIC — deliberately. Only SteamworksBackend.cpp may include a Valve header,
	# and keeping the SDK off the interface makes that invariant STRUCTURAL: an attempt to
	# #include <steam/...> from the editor, the runtime or a test does not resolve at all, rather
	# than compiling fine and being caught later by the CI grep. The grep stays as a second net
	# for files inside this target. (Contrast the Vulkan block above, which is PUBLIC because
	# consumers legitimately compile against those headers.)
	target_include_directories(OloEngine PRIVATE "${OLO_STEAM_INCLUDE_DIR}")
	target_link_libraries(OloEngine "${OLO_STEAM_IMPORT_LIB}")
	# NOTE: Valve's headers trip C4828 under /utf-8. That is suppressed with a push/disable
	# around the #include in SteamworksBackend.cpp itself, NOT here — set_source_files_properties
	# is directory-scoped and silently does nothing from the wrong CMakeLists, which is a trap
	# worth not re-walking into (see the comment in that file).
endif()

if(OLO_WITH_STEAM AND OLO_WITH_STEAM_STUB_SDK)
	# Stub path: our own headers, and the symbols come from a .cpp carried in the normal source
	# list — nothing external to find, link or stage. Deliberately buildable on every platform so
	# CI can run this job wherever it is cheapest.
	# PRIVATE for the same reason as the real SDK path above: the stub tree also provides a
	# `steam/steam_api.h`, and letting it leak onto the interface would let an editor or test TU
	# include Valve's API surface in a stub build but not a real-SDK one — the worst possible
	# asymmetry, since CI only ever builds the stub.
	target_include_directories(OloEngine PRIVATE src/Platform/Steam/StubSDK)
	message(STATUS "Steamworks: building against hand-written STUB headers (CI anti-rot path)")
endif()

# PUBLIC and defined in EVERY branch, deliberately spelled out rather than folded into the blocks
# above. The editor UI, the Lua bindings and the test target's SKIP logic all branch on these, so
# every TU must agree on their values — a one-sided definition is the classic footgun here, and is
# why OLO_ENABLE_CSHARP_SCRIPTING (:432) and OLO_WITH_VULKAN (above) are both written this way.
if(OLO_WITH_STEAM)
	target_compile_definitions(OloEngine PUBLIC OLO_WITH_STEAM=1)
else()
	target_compile_definitions(OloEngine PUBLIC OLO_WITH_STEAM=0)
endif()
if(OLO_WITH_STEAM_STUB_SDK)
	target_compile_definitions(OloEngine PUBLIC OLO_WITH_STEAM_STUB_SDK=1)
else()
	target_compile_definitions(OloEngine PUBLIC OLO_WITH_STEAM_STUB_SDK=0)
endif()

# Asset-import format dependencies (#655), gated on the OLO_WITH_* options (root CMakeLists).
# The OLO_WITH_* compile definitions are PUBLIC so both the engine TUs AND the test target's
# conditional coverage see them; the translators' .cpp self-guard on these macros.
if(OLO_WITH_ALEMBIC)
	target_link_libraries(OloEngine Alembic::Alembic)  # propagates Imath::Imath + includes
	target_compile_definitions(OloEngine PUBLIC OLO_WITH_ALEMBIC=1)
endif()
if(OLO_WITH_MATERIALX)
	target_link_libraries(OloEngine MaterialXCore MaterialXFormat)
	target_compile_definitions(OloEngine PUBLIC OLO_WITH_MATERIALX=1)
	# assimp and MaterialXFormat each STATICALLY bundle their own pugixml (assimp v1.16 vs
	# MaterialX v1.9), both exporting global pugi:: symbols -> LNK2005 at every exe that links
	# OloEngine. /FORCE:MULTIPLE makes the linker keep the FIRST definition; assimp is linked
	# earlier (see the assimp entry in the main target_link_libraries above), so assimp's pugixml
	# wins and assimp's own .dae/XML importers keep their matching copy. MaterialX's .mtlx parsing
	# then runs against assimp's pugixml — pugixml's public class ABI (xml_document/xml_node handle
	# structs) is stable across these versions, and MeshInterchangeTest.MaterialXReadsStandardSurface
	# Factors verifies .mtlx parsing produces correct values at runtime (the real proof the merge is
	# safe). /IGNORE:4006 silences the resulting "symbol already defined" warnings. PUBLIC so it
	# reaches every consuming exe (editor/tests/runtime/server).
	if(MSVC)
		# /IGNORE:4217 silences the LNK4217 flood from the static-monolithic OpenUSD
		# build: usd_m.lib's headers declare its symbols __declspec(dllimport) (the
		# upstream default targets a shared build), so every one of the hundreds of
		# pxr symbols UsdMeshImporter references is reported as "locally defined
		# symbol imported". It is a linkage-style mismatch, not a correctness one:
		# the symbols resolve to the static definitions. (No test imports a USD stage,
		# so nothing in the suite checks that at runtime.) Nothing actionable, hundreds
		# of lines per link, so it buries real warnings.
		target_link_options(OloEngine PUBLIC "/FORCE:MULTIPLE" "/IGNORE:4006" "/IGNORE:4217")
	endif()
endif()
if(OLO_WITH_USD)
	# Resolve OpenUSD: build static-monolithic USD from source via ExternalProject, against vcpkg's
	# oneTBB, into a per-user cache. Sets the OloEngine_USD_* paths, the GLOBAL TBB::tbb target and
	# the olo_usd_ext target. USD's CMake is install-centric (its runtime plugInfo tree is produced
	# by the install step), so it is NOT FetchContent'd. See docs/agent-rules/asset-import-usd-alembic.md.
	include(${CMAKE_SOURCE_DIR}/cmake/vendor/OpenUSD.cmake)
	add_dependencies(OloEngine olo_usd_ext)   # build USD before the engine (and downstream exe) link
	# OLO_WITH_USD and USD's include directory reach ONLY the TUs that use them (#1386). No header
	# outside USD/ tests the macro, and UsdMeshImporter.h is included only by these TUs; a new
	# `#if defined(OLO_WITH_USD)` elsewhere must be added to this list. USD's install prefix used
	# to ship its own oneTBB headers (2022.2), and as a PUBLIC include directory they shadowed
	# vcpkg's (2023.1) in every TU, OpenVDB's users included; since #1575 USD is built against
	# vcpkg's oneTBB and ships none. These TUs skip the precompiled header: a define the PCH was not
	# built with must not be mixed into one, and MSVC's STL fixes its deprecation macros when the
	# PCH is built, so the silencers below would arrive too late.
	set(_olo_usd_tus
		"${CMAKE_CURRENT_SOURCE_DIR}/src/OloEngine/Asset/AssetExtensions.cpp"
		"${CMAKE_CURRENT_SOURCE_DIR}/src/OloEngine/Asset/Interchange/MeshImporterRegistry.cpp"
		"${CMAKE_CURRENT_SOURCE_DIR}/src/OloEngine/Asset/Interchange/USD/UsdMeshImporter.cpp")
	set_property(SOURCE ${_olo_usd_tus} TARGET_DIRECTORY OloEngine APPEND PROPERTY COMPILE_DEFINITIONS OLO_WITH_USD=1)
	set_property(SOURCE ${_olo_usd_tus} TARGET_DIRECTORY OloEngine PROPERTY SKIP_PRECOMPILE_HEADERS ON)
	unset(_olo_usd_tus)
	# The USD paths carry a $<CONFIG> genexpr (config-matched build) so a Debug engine links Debug
	# USD and a Release/RelWithDebInfo engine links Release USD — no CRT mismatch.
	# USD's own headers use C++23-deprecated std::aligned_storage and has_denorm, which the
	# -Werror=deprecated-declarations rule (#1501) would reject. Silence exactly those two, in
	# the one TU that includes USD. Not SYSTEM: it would reorder the search path for every
	# header this TU includes, which only this one TU's include list needs.
	set(_olo_usd_importer "${CMAKE_CURRENT_SOURCE_DIR}/src/OloEngine/Asset/Interchange/USD/UsdMeshImporter.cpp")
	set_property(SOURCE "${_olo_usd_importer}" TARGET_DIRECTORY OloEngine APPEND PROPERTY
		INCLUDE_DIRECTORIES "${OloEngine_USD_INCLUDE_DIR}")
	set_property(SOURCE "${_olo_usd_importer}" TARGET_DIRECTORY OloEngine APPEND PROPERTY
		COMPILE_DEFINITIONS _SILENCE_CXX23_ALIGNED_STORAGE_DEPRECATION_WARNING _SILENCE_CXX23_DENORM_DEPRECATION_WARNING)
	unset(_olo_usd_importer)
	# oneTBB is vcpkg's TBB::tbb, the one OpenVDB links too (#1575): never a second tbb12 archive.
	# cmake/OneTbbGuard.cmake fails the configure if one reaches a link. Shlwapi (Path*) + Dbghelp
	# (Sym*) + Ws2_32 are the Windows system libs USD's Arch/Tf need (verified via the USD smoke test).
	target_link_libraries(OloEngine "${OloEngine_USD_LIB}" TBB::tbb)
	if(MSVC)
		target_link_libraries(OloEngine Shlwapi Dbghelp Ws2_32)
	endif()
	# USD registers Sdf file formats + schemas via static-init side effects; without a
	# whole-archive force-link the linker discards those objects and UsdStage::Open fails.
	#
	# FULL PATH, not the bare `usd_m` (#697). CMake sets MSVC TRUE for clang-cl too, so
	# this branch is taken under the clangcl / clangcl-asan presets — and lld-link, unlike
	# link.exe, will NOT resolve a bare /WHOLEARCHIVE: name against /LIBPATH. It killed
	# every clangcl link with `could not open 'usd_m': no such file or directory`. A full
	# path force-links under both linkers (verified LLD 21.1.8 / link.exe 14.51), and
	# OloEngine_USD_LIB's $<CONFIG> genexpr makes it config-matched into the bargain.
	# Do NOT delete the option to "fix" a whole-archive error — it is load-bearing under
	# both linkers, silently at runtime for link.exe and loudly at link for lld-link.
	# Full linker matrix + failure modes: docs/agent-rules/openusd-build-and-link.md.
	if(MSVC)
		target_link_options(OloEngine PUBLIC "/WHOLEARCHIVE:${OloEngine_USD_LIB}")
	endif()
	# Ship USD's plugInfo resource tree next to every consuming executable — PlugRegistry needs
	# it at runtime to map .usda/.usdc/.usdz -> file-format plugin (see UsdMeshImporter). The exe
	# CMake (OloEditor/OloRuntime) POST_BUILD-copies OLO_USD_PLUGIN_TREE to <exe dir>/usd.
	set(OLO_USD_PLUGIN_TREE "${OloEngine_USD_PLUGIN_TREE}" CACHE INTERNAL "USD plugInfo tree to stage next to exes")
	# OloEngine-Tests is added above this line, so it reads the tree from this property at generate time.
	if(NOT OloEngine_USD_PLUGIN_TREE)
		message(FATAL_ERROR "OLO_WITH_USD is ON but cmake/vendor/OpenUSD.cmake set no OloEngine_USD_PLUGIN_TREE")
	endif()
	set_property(TARGET OloEngine PROPERTY OLO_USD_PLUGIN_TREE "${OloEngine_USD_PLUGIN_TREE}")
	message(STATUS "OLO_WITH_USD: OpenUSD (.usd/.usda/.usdc/.usdz) import enabled")
endif()

# Tracy — only link the client library when profiling is on. Tracy's TracyClient.cpp
# contains file-scope globals (Profiler, _memory_span_cache) whose constructors fire
# unconditionally if the lib is linked, regardless of the TRACY_ENABLE compile def.
# The TSan preset turns the option off so those globals never make it into the binary
# (avoids tracy_rpmalloc.cpp's static-init-order race that TSan halts on).
if(TRACY_ENABLE)
	target_link_libraries(OloEngine Tracy::TracyClient)
endif()

# OpenGL — platform-specific library name
find_package(OpenGL REQUIRED)
target_link_libraries(OloEngine OpenGL::GL)

# Shader compilation libraries (shaderc, spirv-cross, glslang, SPIRV-Tools)
if(MSVC)
	if(NOT DEFINED ENV{VULKAN_SDK})
		message(FATAL_ERROR
			"VULKAN_SDK environment variable is not set.\n"
			"Install the Vulkan SDK from https://vulkan.lunarg.com/sdk/home and "
			"ensure the VULKAN_SDK environment variable points to the installation directory.")
	endif()

	# Resolve debug/release library paths — CI headless SDK installs may lack debug libs.
	set(_vk_lib "$ENV{VULKAN_SDK}/Lib")
	set(_shaderc_dll_suffix "")
	foreach(_base shaderc_shared spirv-cross-core spirv-cross-glsl)
		set(_dbg "${_vk_lib}/${_base}d.lib")
		set(_rel "${_vk_lib}/${_base}.lib")
		if(NOT EXISTS "${_rel}")
			message(FATAL_ERROR
				"Vulkan SDK release library not found at '${_rel}'. Install / repair "
				"the Vulkan SDK from https://vulkan.lunarg.com/sdk/home and make sure "
				"the shaderc_shared + spirv-cross-{core,glsl} components are present.")
		endif()
		# The `debug`/`optimized` keywords select by CONFIG, which is only a PROXY for the
		# CRT — and ASan/fuzzing force the release CRT in EVERY config, Debug included
		# (cmake/Sanitizers.cmake). Taking the debug SDK libs there produces
		# `/failifmismatch: '_ITERATOR_DEBUG_LEVEL': ... spirv-cross-cored.lib has value 2`
		# at link (issue #1096). CMAKE_MAP_IMPORTED_CONFIG_DEBUG cannot cover these: they
		# are raw paths from find_library, not imported targets.
		if(NOT EXISTS "${_dbg}")
			message(STATUS "Vulkan SDK debug lib not found (${_base}d.lib), using release for all configs")
			list(APPEND _vk_shader_libs "${_rel}")
		elseif(OLO_ENABLE_ASAN OR OLO_ENABLE_FUZZING)
			list(APPEND _vk_shader_libs "${_rel}")
		else()
			list(APPEND _vk_shader_libs debug "${_dbg}" optimized "${_rel}")
			if(_base STREQUAL "shaderc_shared")
				set(_shaderc_dll_suffix "$<$<CONFIG:Debug>:d>")
			endif()
		endif()
	endforeach()
	set_property(TARGET OloEngine PROPERTY OLO_SHADERC_RUNTIME_DLL
		"$ENV{VULKAN_SDK}/Bin/shaderc_shared${_shaderc_dll_suffix}.dll")

	# Windows: link from Vulkan SDK + CMake imported targets
	target_link_libraries(OloEngine
		Vulkan::glslang
		Vulkan::SPIRV-Tools
		${_vk_shader_libs}
	)
else()
	# Linux: find all shader-related libraries from system packages
	#
	# SPIRV-Cross stays SYSTEM here, always and deliberately (issue #1009): its
	# headers come from /usr/include and its libraries from apt, one matched set.
	# Only shaderc may be redirected, and only to a prefix proven above to carry
	# no spirv_cross headers.
	if(OLO_SHADERC_ROOT)
		# NO_DEFAULT_PATH: half a redirect — the staged headers with the system
		# library — is the skew this whole mechanism exists to prevent, so a
		# staged root that cannot supply the library must FAIL rather than fall
		# back to apt's.
		find_library(SHADERC_LIB NAMES shaderc_shared shaderc
			HINTS "${OLO_SHADERC_ROOT}/lib" "${OLO_SHADERC_ROOT}/lib64"
			NO_DEFAULT_PATH)
		if(NOT SHADERC_LIB)
			message(FATAL_ERROR
				"OLO_SHADERC_ROOT='${OLO_SHADERC_ROOT}' supplies shaderc headers but no shaderc "
				"library under lib/ or lib64/. Falling back to the system one would pair headers "
				"from one build with a library from another — see issue #1139.")
		endif()
		message(STATUS "shaderc: ${SHADERC_LIB} (staged, OLO_SHADERC_ROOT)")
	else()
		find_library(SHADERC_LIB NAMES shaderc_shared shaderc)
	endif()
	if(OLO_SPIRV_CROSS_ROOT)
		# NO_DEFAULT_PATH for the same reason as shaderc above: half a redirect —
		# staged headers with the system archives — is precisely the mismatch this
		# mechanism exists to prevent, so a staged root that cannot supply the
		# archives must FAIL rather than quietly fall back to apt's.
		find_library(SPIRV_CROSS_CORE_LIB NAMES spirv-cross-core
			HINTS "${OLO_SPIRV_CROSS_ROOT}/lib" "${OLO_SPIRV_CROSS_ROOT}/lib64" NO_DEFAULT_PATH)
		find_library(SPIRV_CROSS_GLSL_LIB NAMES spirv-cross-glsl
			HINTS "${OLO_SPIRV_CROSS_ROOT}/lib" "${OLO_SPIRV_CROSS_ROOT}/lib64" NO_DEFAULT_PATH)
		# The C wrapper is looked for ONLY in the staged root, never on the system.
		# The engine includes <spirv_cross/spirv_cross.hpp> and no C header, so this
		# is optional everywhere — but letting it resolve to apt's shared library
		# beside staged core/glsl archives would reintroduce the skew by the one
		# route the two find_library calls above have closed.
		find_library(SPIRV_CROSS_C_LIB NAMES spirv-cross-c-shared
			HINTS "${OLO_SPIRV_CROSS_ROOT}/lib" "${OLO_SPIRV_CROSS_ROOT}/lib64" NO_DEFAULT_PATH)
		message(STATUS "SPIRV-Cross: ${SPIRV_CROSS_CORE_LIB} (staged, OLO_SPIRV_CROSS_ROOT)")
	else()
		find_library(SPIRV_CROSS_CORE_LIB NAMES spirv-cross-core)
		find_library(SPIRV_CROSS_GLSL_LIB NAMES spirv-cross-glsl)
		find_library(SPIRV_CROSS_C_LIB NAMES spirv-cross-c-shared)
	endif()
	find_library(GLSLANG_LIB NAMES glslang)
	find_library(SPIRV_LIB NAMES SPIRV)
	find_library(SPIRV_TOOLS_LIB NAMES SPIRV-Tools)
	find_library(MACHINE_INDEPENDENT_LIB NAMES MachineIndependent)
	find_library(OS_DEPENDENT_LIB NAMES OSDependent)
	find_library(GENERIC_CODEGEN_LIB NAMES GenericCodeGen)

	# THE GLSLANG LIBRARIES ARE APT'S libshaderc's DEPENDENCY, NOT OURS. No
	# engine TU includes a glslang header (`grep -rn '#include <glslang' src/`
	# is empty); the five below are here because Debian/Ubuntu build libshaderc
	# against the SYSTEM glslang shared libraries and leave the link
	# unsatisfied otherwise. A staged shaderc is built the upstream way, with
	# glslang and SPIRV-Tools linked INTO it, so requiring them there would
	# demand libraries that correctly do not exist — and, worse, would pull
	# apt's glslang 15.1.0 in beside the staged one.
	# GLSL BEFORE CORE when the archives are staged, and the asymmetry is
	# deliberate rather than an oversight. `spirv-cross-glsl` depends on
	# `spirv-cross-core`, and GNU ld resolves a static archive only against
	# undefined symbols it has already seen — so a dependent must precede its
	# dependency. The system order below is left exactly as it was because it
	# links today and a reorder there buys nothing but a chance to break the
	# self-hosted arm; a fresh from-source pair gets the order that is actually
	# correct.
	if(OLO_SPIRV_CROSS_ROOT)
		set(_olo_shader_libs ${SHADERC_LIB} ${SPIRV_CROSS_GLSL_LIB} ${SPIRV_CROSS_CORE_LIB})
	else()
		set(_olo_shader_libs ${SHADERC_LIB} ${SPIRV_CROSS_CORE_LIB} ${SPIRV_CROSS_GLSL_LIB})
	endif()
	set(_olo_required_libs SHADERC_LIB SPIRV_CROSS_CORE_LIB SPIRV_CROSS_GLSL_LIB)
	if(NOT OLO_SHADERC_ROOT)
		list(APPEND _olo_shader_libs
			${GLSLANG_LIB} ${SPIRV_LIB} ${SPIRV_TOOLS_LIB}
			${MACHINE_INDEPENDENT_LIB} ${OS_DEPENDENT_LIB} ${GENERIC_CODEGEN_LIB})
		list(APPEND _olo_required_libs
			GLSLANG_LIB SPIRV_LIB SPIRV_TOOLS_LIB
			MACHINE_INDEPENDENT_LIB OS_DEPENDENT_LIB GENERIC_CODEGEN_LIB)
	endif()
	foreach(_lib ${_olo_required_libs})
		if(NOT ${_lib})
			message(FATAL_ERROR "Required shader library not found: ${_lib}. "
				"Install the Vulkan SDK / shader development packages.")
		endif()
	endforeach()
	target_link_libraries(OloEngine ${_olo_shader_libs})
	if(SPIRV_CROSS_C_LIB)
		target_link_libraries(OloEngine ${SPIRV_CROSS_C_LIB})
	endif()
endif()

# THE SHADER TOOLCHAIN FLOOR (issue #1139, ADR 0011 amendment (97)) — build and
# run a probe against exactly the shaderc resolved above, so a toolchain that
# cannot compile GL_EXT_descriptor_heap is named HERE rather than 4,000 tests
# into a sanitizer run. Off with the Vulkan backend: the extension is declared
# only inside `#ifdef OLO_VULKAN` arms, which an OLO_WITH_VULKAN=OFF build never
# compiles (vulkan-off.yml is that build).
option(OLO_VERIFY_SHADER_TOOLCHAIN_FLOOR
	"Fail configure when the shader toolchain cannot compile GL_EXT_descriptor_heap (issue #1139)" ON)
if(OLO_WITH_VULKAN AND OLO_VERIFY_SHADER_TOOLCHAIN_FLOOR)
	if(MSVC)
		set(_olo_floor_libs ${_vk_shader_libs})
		set(_olo_floor_includes "${OLO_VULKAN_SDK_INCLUDE_DIR}")
	else()
		set(_olo_floor_libs ${_olo_shader_libs})
		set(_olo_floor_includes "${OLO_SHADERC_STAGED_INCLUDE_DIR}" "${OLO_VULKAN_SDK_INCLUDE_DIR}")
	endif()
	# The floor header lives in the engine's source tree and is deliberately
	# dependency-free so the probe can compile against it without the engine.
	list(APPEND _olo_floor_includes "${CMAKE_CURRENT_SOURCE_DIR}/src")
	list(REMOVE_ITEM _olo_floor_includes "")
	olo_verify_shader_toolchain_floor(
		INCLUDE_DIRS ${_olo_floor_includes}
		LIBRARIES ${_olo_floor_libs})
endif()

# Mono (C# scripting) — Windows-only for now
if(MSVC)
	target_link_libraries(OloEngine
		debug ${CMAKE_CURRENT_SOURCE_DIR}/mono/lib/Debug/libmono-static-sgen.lib
		optimized ${CMAKE_CURRENT_SOURCE_DIR}/mono/lib/Release/libmono-static-sgen.lib
	)
	target_compile_definitions(OloEngine PUBLIC OLO_ENABLE_CSHARP_SCRIPTING=1)
else()
	target_compile_definitions(OloEngine PUBLIC OLO_ENABLE_CSHARP_SCRIPTING=0)
endif()

# Platform-specific system libraries
if(MSVC)
	target_link_libraries(OloEngine
		BCrypt
		DbgHelp.lib
		dwmapi
		Iphlpapi   # GetAdaptersAddresses — NetworkLobby LAN-discovery broadcast enumeration
		Synchronization
		Version
		ws2_32
		WinMM
	)
else()
	find_package(Threads REQUIRED)
	target_link_libraries(OloEngine
		Threads::Threads
		${CMAKE_DL_LIBS}
	)

	# std::stacktrace runtime. Platform/OpenGL/OpenGLDebug.cpp calls
	# std::stacktrace::current() behind __has_include(<stacktrace>). On GCC's
	# libstdc++ (GCC 12+) that implementation lives in a SEPARATE archive,
	# libstdc++exp.a, which is NOT linked by default — so on Linux/Clang (the
	# sanitizer CI) and GCC the OpenGLDebug.cpp.o references are undefined at
	# every executable link:
	#   ld.lld: error: undefined symbol: std::__stacktrace_impl::_S_current(...)
	#   ld.lld: error: undefined symbol: std::stacktrace_entry::_Info::_M_populate(...)
	# MSVC's STL resolves std::stacktrace via DbgHelp (linked in the MSVC branch
	# above), and libc++ gates the header out, so this is a libstdc++-only need.
	# check_linker_flag adds the lib only where it actually exists (a no-op on
	# libc++ / toolchains without it), and as an OloEngine link dep CMake orders
	# it after libOloEngine.a so the static-archive references resolve.
	include(CheckLinkerFlag)
	check_linker_flag(CXX "-lstdc++exp" OLO_HAVE_LIBSTDCXXEXP)
	if(OLO_HAVE_LIBSTDCXXEXP)
		target_link_libraries(OloEngine stdc++exp)
	else()
		# Some GCC toolchains ship <stacktrace> but NOT libstdc++exp on the default
		# library search path — notably the RHEL/Rocky gcc-toolset-N SCL packages
		# (e.g. gcc-toolset-15), which omit libstdc++exp.a even though a compatible
		# copy exists under the base GCC install. Without it the OpenGLDebug.cpp
		# std::stacktrace call is undefined at every executable link. Search the
		# base GCC lib dirs and add the newest match explicitly.
		#
		# THIS BRANCH USED TO BE `elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")`, on
		# the stated premise that "Clang already resolves -lstdc++exp via its
		# selected GCC install, so the check above passes". On Rocky 10 that premise
		# is exactly backwards, and it cost a 68-minute CI run to find out (#1009):
		#
		#   $ clang++ -v … | grep 'Selected GCC installation'
		#   Selected GCC installation: /opt/rh/gcc-toolset-15/…/x86_64-redhat-linux/15
		#   $ clang++ -lstdc++exp t.cc
		#   ld: cannot find -lstdc++exp: No such file or directory
		#
		# Clang's selected GCC install IS the toolset — i.e. the one install that
		# omits the archive — while the base GCC 14 next to it has it. So Clang is
		# not the case that needs no help; it is the case most likely to need it.
		# Gating on the compiler was guessing at the cause of a missing library;
		# `check_linker_flag` already measured it, and its answer is the only
		# condition this branch should read.
		#
		# The cross-version link (a base-GCC-14 archive against a toolset-15
		# libstdc++) was verified on that host rather than assumed: a std::stacktrace
		# program built with clang++ 21 and `-L/usr/lib/gcc/x86_64-redhat-linux/14`
		# links and prints a correct frame count.
		# Only libstdc++ needs this at all — libc++ gates <stacktrace> out, so
		# nothing references the symbols and there is nothing to link. Widening the
		# branch from GNU-only to all compilers would otherwise hand every libc++
		# build a warning about a library it has no use for, and a warning that is
		# noise on a supported configuration trains people to ignore the one that
		# isn't.
		include(CheckCXXSourceCompiles)
		check_cxx_source_compiles("
			#include <version>
			#ifndef __GLIBCXX__
			#error not libstdc++
			#endif
			int main() { return 0; }
		" OLO_STDLIB_IS_LIBSTDCXX)

		file(GLOB _olo_stdcxxexp_candidates
			/usr/lib/gcc/*/*/libstdc++exp.a
			/usr/lib64/gcc/*/*/libstdc++exp.a)
		if(NOT OLO_STDLIB_IS_LIBSTDCXX)
			message(STATUS "libstdc++exp not needed: this toolchain is not libstdc++.")
		elseif(_olo_stdcxxexp_candidates)
			list(SORT _olo_stdcxxexp_candidates COMPARE NATURAL ORDER DESCENDING)
			list(GET _olo_stdcxxexp_candidates 0 _olo_stdcxxexp_lib)
			get_filename_component(_olo_stdcxxexp_dir "${_olo_stdcxxexp_lib}" DIRECTORY)
			message(STATUS "libstdc++exp not on the default link path; using "
				"${_olo_stdcxxexp_lib} for std::stacktrace (base-GCC fallback for a "
				"toolset that omits it).")
			# PUBLIC so the -L and the lib propagate to the executables that actually
			# link (tests / editor / runtime); -L precedes the -lstdc++exp search.
			target_link_options(OloEngine PUBLIC "-L${_olo_stdcxxexp_dir}")
			target_link_libraries(OloEngine stdc++exp)
			set(OLO_HAVE_LIBSTDCXXEXP TRUE)
		else()
			message(WARNING "libstdc++exp (std::stacktrace) not found. Executable links that "
				"reference std::stacktrace (Platform/OpenGL/OpenGLDebug.cpp) will fail to resolve "
				"std::__stacktrace_impl::_S_current. Install libstdc++-static / the matching "
				"libstdc++exp for your GCC, or use a toolchain that ships it.")
		endif()
	endif()
endif()

# When fuzzing is enabled, instrument OloEngine with ASan/UBSan. Helper is
# defined in cmake/Fuzzing.cmake and is a no-op when OLO_ENABLE_FUZZING=OFF
# (so this is safe to call unconditionally). PUBLIC linkage of the sanitiser
# runtime libs propagates to downstream consumers (OloEditor / OloRuntime /
# OloServer / fuzz harnesses), which need the asan_dynamic.lib import lib at
# link time but don't need to be instrumented themselves.
olo_apply_fuzz_sanitizer(OloEngine)

# --------------------------------------------------------------------------
# The other two engine archives (issue #762).
#
# OloEngine/src/CMakeLists.txt splits the engine's sources across three static libraries so no
# single COFF archive approaches the format's hard 4 GiB ceiling. `OloEngine` remains the target
# everything outside the engine links, and the one this file configures above; the two parts need
# the same build settings, and get them two ways:
#
#   * PUBLIC usage requirements — include directories, ENTT_USE_ATOMIC / SOL_ALL_INTEGER_VALUES_FIT
#     and the rest of the PUBLIC definitions, cxx_std_23, every third-party link — arrive through
#     `target_link_libraries(<part> OloEngine)` below.
#   * PRIVATE settings do NOT propagate, so they are applied here explicitly. That list must stay
#     in step with the PRIVATE settings applied to OloEngine near the top of this file: a part
#     compiled without OLO_DIST, or with a different runtime library, is an ODR violation that
#     links cleanly and misbehaves at runtime, which is far worse than the build error it isn't.
#     The one PRIVATE setting deliberately NOT mirrored is the Steamworks include directory: the
#     single TU allowed to include a Valve header (Platform/Steam/SteamworksBackend.cpp, enforced
#     by a CI grep) is in the core part, so the other two have no use for it.
#
# The link is deliberately mutual (`OloEngine` also links the parts, below): the parts call back
# into core engine code and core calls into them. CMake documents cycles between STATIC libraries
# as supported and repeats them on the link line, so this is a declared cycle, not an oversight.
foreach(_olo_part IN LISTS OLO_ENGINE_LIBRARY_PARTS)
	if(_olo_part STREQUAL "OloEngine")
		continue()  # configured above, in full
	endif()

	olo_set_output_directories(${_olo_part})
	olo_enable_lto(${_olo_part})
	olo_enable_pch(${_olo_part} src/OloEnginePCH.h)
	olo_set_compiler_options(${_olo_part})
	olo_set_common_definitions(${_olo_part})
	olo_apply_fuzz_sanitizer(${_olo_part})

	target_compile_features(${_olo_part} PUBLIC cxx_std_23)
	target_compile_definitions(${_olo_part} PRIVATE
							_CRT_SECURE_NO_WARNINGS
							GLFW_INCLUDE_NONE
							IMGUI_DEFINE_MATH_OPERATORS
							YAML_CPP_STATIC_DEFINE
							OLO_ENGINE_VERSION="${CMAKE_PROJECT_VERSION}"
	)

	if(OLO_ENABLE_UNITY_BUILD)
		set_target_properties(${_olo_part} PROPERTIES
			UNITY_BUILD ON
			UNITY_BUILD_BATCH_SIZE 16
		)
	endif()

	# Plain signature throughout: this file already uses it for OloEngine, and CMake rejects
	# mixing the plain and keyword forms on one target.
	target_link_libraries(${_olo_part} OloEngine)

	# The parts compile the same generated .inl files OloEngine does. The mutual link would
	# order this anyway, but stating it keeps the codegen edge readable and independent of
	# how CMake chooses to break the cycle.
	add_dependencies(${_olo_part} GenerateBindings)
endforeach()

# Close the cycle so anything linking OloEngine gets all three archives.
target_link_libraries(OloEngine OloEngineRenderer OloEngineContent)

# How many times a cyclically-dependent static library is repeated on the link line. CMake's
# default is 2, which is enough for a two-member cycle; this is a THREE-member one, so a symbol
# chain that alternates core -> renderer -> content -> core needs a third pass to resolve.
#
# This is invisible on the primary MSVC toolchain — link.exe resolves lazily out of archives and
# does not care about command-line order — so the Windows evidence that all three app targets
# link cannot rule the problem out. It is the single-pass GNU/LLVM linkers used by the Linux jobs
# (OloServer, the sanitizer builds) that would report it, as `undefined reference`. Setting it
# costs a slightly longer link line and nothing else, so it is set rather than discovered.
set_target_properties(OloEngine OloEngineRenderer OloEngineContent
	PROPERTIES LINK_INTERFACE_MULTIPLICITY 3)
