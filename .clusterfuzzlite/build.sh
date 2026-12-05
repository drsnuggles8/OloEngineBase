#!/usr/bin/env bash
set -euo pipefail

case "$SANITIZER" in
    address) sanitizer=asan ;;
    undefined) sanitizer=ubsan ;;
    *) echo "Unsupported ClusterFuzzLite sanitizer: $SANITIZER" >&2; exit 1 ;;
esac

build_dir="$WORK/oloengine"
build_jobs=${OLO_CFL_BUILD_JOBS:-4}
export VCPKG_MAX_CONCURRENCY="$build_jobs"
# ClusterFuzzLite places build-out in its mounted GitHub workspace.
if [[ ${OUT##*/} == build-out ]]; then
    export VCPKG_DEFAULT_BINARY_CACHE="${OUT%/*}/olo-cflite-vcpkg-cache"
    mkdir -p "$VCPKG_DEFAULT_BINARY_CACHE"
fi

# Let CMake instrument only the engine and harnesses. Use libstdc++ to
# match the vcpkg ports and Ubuntu's shader libraries.
unset CFLAGS CXXFLAGS
export CC=/opt/olo-llvm/bin/clang
export CXX=/opt/olo-llvm/bin/clang++
export OLO_CFLITE_SANITIZER="$SANITIZER"
cmake -S . -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_SCAN_FOR_MODULES=OFF \
    -DCMAKE_CXX_FLAGS_RELEASE="-O1 -gline-tables-only -DNDEBUG" \
    -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" \
    -DVCPKG_TARGET_TRIPLET=x64-linux-cflite -DVCPKG_HOST_TRIPLET=x64-linux \
    -DVCPKG_OVERLAY_TRIPLETS="$PWD/cmake/triplets" \
    -DVCPKG_OVERLAY_PORTS="$PWD/cmake/overlay-ports" \
    -DBUILD_TESTS=OFF -DOLO_ENABLE_LTO=OFF -DOLO_WITH_VULKAN=OFF \
    -DOLO_WITH_ALEMBIC=OFF -DOLO_WITH_MATERIALX=OFF -DOLO_WITH_OPENVDB=OFF \
    -DOLO_WITH_USD=OFF -DOLO_VIDEO_FFMPEG=OFF \
    -DOLO_ENABLE_FUZZING=ON -DOLO_FUZZ_SANITIZER="$sanitizer" \
    -DOLO_LIB_FUZZING_ENGINE="$LIB_FUZZING_ENGINE"
cmake --build "$build_dir" --target "${OLO_CFL_BUILD_TARGET:-OloEngine-Fuzz}" --parallel "$build_jobs"

# The OSS-Fuzz runner is a separate image. Copy the non-glibc dependencies
# with their SONAMEs and use a relative RPATH for direct and transitive loads.
mkdir -p "$OUT/lib"
packaged=0
for fuzzer in "$build_dir"/OloEngine/tests/Fuzzing/Fuzz*; do
    [[ -x "$fuzzer" && -f "$fuzzer" ]] || continue
    name=${fuzzer##*/}
    cp "$fuzzer" "$fuzzer"_seed_corpus.zip "$OUT/"
    dependencies=$(ldd "$fuzzer")
    if [[ "$dependencies" == *"not found"* ]]; then
        printf '%s\n' "$dependencies" >&2
        exit 1
    fi
    while read -r library delimiter source _; do
        [[ "$delimiter" == '=>' && "$source" == /* ]] || continue
        case "$library" in
            libc.so.*|libm.so.*|libdl.so.*|libpthread.so.*|librt.so.*) continue ;;
        esac
        cp --update=none -L "$source" "$OUT/lib/$library"
    done <<< "$dependencies"
    patchelf --force-rpath --set-rpath '$ORIGIN/lib' "$OUT/$name"
    packaged=$((packaged + 1))
done

if (( packaged == 0 )); then
    echo "No fuzzer binaries were packaged" >&2
    exit 1
fi
