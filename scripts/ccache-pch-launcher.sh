#!/bin/sh
# ccache-pch-launcher.sh <ccache> <compiler> <args...>
#
# Compiler launcher that runs every compile through ccache unchanged, except a compile
# that produces a precompiled header. For those, clear ccache's base_dir and use
# dependency mode with a fresh cache namespace for GCC.
# Wired up by cmake/CompilerCache.cmake; issue #1460 has the failure it prevents.
#
# Why only the PCH, and why base_dir. base_dir makes two checkouts at different
# absolute roots hash alike, which is how the two olo-ci runner slots share objects.
# That is safe for an object, because -ffile-prefix-map makes its bytes independent of
# the root. It is NOT safe for a .pch: clang records the absolute path of every header
# it read, and a consumer that includes one of those headers through its own root gets
# a second copy of each `#pragma once` header -- "redefinition of 'ArraySize'", with the
# previous definition in the OTHER slot's checkout.
#
# The key collision is the non-obvious part. For Clang, ccache serves a PCH only from
# direct mode, and each slot's direct-mode manifest entry is private to
# it (it hashes cmake_pch.hxx, whose #include line is absolute). But the RESULT key is
# computed from the preprocessed output, which base_dir makes root-independent, so both
# slots store their .pch under ONE result key and each overwrites the other's. Slot 1's
# own manifest entry then leads it to slot 2's .pch. Clearing base_dir for this one
# compile puts the absolute root back into both keys, so each slot keeps its own PCH.
#
# Nothing else is lost: a PCH consumer's key includes the .pch file's hash, which already
# differs per slot, so PCH consumers never shared across slots; non-PCH objects still do.
#
# `CCACHE_BASEDIR=` (set, empty) rather than `unset`: an empty environment value also
# overrides a base_dir set in ccache.conf; unset would let the file's value through.
#
# GCC can also serve a .gch from preprocessor mode. A header can change its source
# bytes without changing its preprocessed output, so GCC can re-read a changed
# #pragma once header already in the cached PCH and emit duplicate definitions
# (#2011, ccache/ccache#1615). CMake's -MD gives ccache dependency mode the full
# header contents. A new namespace skips old manifest entries that already point at
# stale .gch files.

ccache="$1"
shift

header_input=no
for arg in "$@"; do
    case "$arg" in
        -emit-pch)
            CCACHE_BASEDIR= exec "$ccache" "$@"
            ;;
        c-header | c++-header | -xc-header | -xc++-header)
            header_input=yes
            ;;
    esac
done

if [ "$header_input" = yes ]; then
    CCACHE_BASEDIR= CCACHE_DEPEND=1 CCACHE_NAMESPACE=olo-gcc-pch-depend-v1 exec "$ccache" "$@"
fi

exec "$ccache" "$@"
