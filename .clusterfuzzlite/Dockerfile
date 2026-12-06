FROM gcr.io/oss-fuzz-base/base-builder:v1@sha256:cad605b956f8d7a51ad216ff632bd8d8cd7236c8bf1e62e0161dc6c2d6b0a6db

# Clang uses libstdc++ 14 for the engine's C++23 library features.
RUN apt-get update && apt-get install -y --no-install-recommends \
    g++-14 \
    autoconf autoconf-archive automake libtool pkg-config ninja-build \
    libgl-dev libglu1-mesa-dev libvulkan-dev \
    libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libxext-dev \
    libwayland-dev wayland-protocols libxkbcommon-dev \
    glslang-dev libshaderc-dev spirv-tools \
    patchelf zip \
    && rm -rf /var/lib/apt/lists/*

RUN python3 -m pip install --no-cache-dir cmake==4.4.2 jinja2==3.1.6

# Match Linux CI's Clang pin. The image's Clang 22 snapshot crashes when
# instantiating EnTT views. Keep just the driver and compiler-rt from the
# full release. The image's LLD handles native objects (LTO is disabled).
RUN set -eu; \
    release=LLVM-23.1.0-Linux-X64; \
    archive="/tmp/$release.tar.xz"; \
    curl -fL --retry 3 --retry-all-errors \
        "https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.0/$release.tar.xz" -o "$archive"; \
    echo "18da30f77f475688a18f7704d23f9f155ae007ed9922dbed6850a9419d9fec8c  $archive" | sha256sum -c -; \
    mkdir -p /opt/olo-llvm; \
    tar -xf "$archive" --strip-components=1 -C /opt/olo-llvm \
        "$release/bin/clang" "$release/bin/clang++" "$release/bin/clang-23" "$release/lib/clang"; \
    ln -s /usr/local/bin/ld.lld /opt/olo-llvm/bin/ld.lld; \
    /opt/olo-llvm/bin/clang++ --version; \
    rm "$archive"

ENV VCPKG_ROOT=/opt/vcpkg
COPY vcpkg.json /tmp/olo-vcpkg.json
RUN git init "$VCPKG_ROOT" \
    && git -C "$VCPKG_ROOT" remote add origin https://github.com/microsoft/vcpkg.git \
    && git -C "$VCPKG_ROOT" fetch --depth 1 origin "$(python3 -c 'import json; print(json.load(open("/tmp/olo-vcpkg.json"))["builtin-baseline"])')" \
    && git -C "$VCPKG_ROOT" checkout --detach FETCH_HEAD \
    && "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics

# SPIRV-Cross is the library FuzzSpirvCross exercises, so build.sh compiles it
# with the harness's sanitizer and coverage flags instead of linking Ubuntu's
# uninstrumented 2021 package. This is the commit of the vulkan-sdk-1.4.357.0
# tag that Linux CI stages (.github/actions/setup-shader-toolchain-linux): move
# the two together.
RUN git init "$SRC/spirv-cross" \
    && git -C "$SRC/spirv-cross" remote add origin https://github.com/KhronosGroup/SPIRV-Cross.git \
    && git -C "$SRC/spirv-cross" fetch --depth 1 origin 6c09849fe88c48eaed08413aa022aaa136a3a057 \
    && git -C "$SRC/spirv-cross" checkout --detach FETCH_HEAD

COPY . $SRC/oloengine
WORKDIR $SRC/oloengine
COPY .clusterfuzzlite/build.sh $SRC/build.sh
RUN chmod +x "$SRC/build.sh"
