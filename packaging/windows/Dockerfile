# Microsoft's Linux DXC release binaries are available for x86-64 only.
ARG TIE_BUILD_PLATFORM=linux/amd64

FROM --platform=${TIE_BUILD_PLATFORM} debian:bookworm-slim AS build-base

RUN apt-get update && apt-get install -y --no-install-recommends \
        binutils-mingw-w64-x86-64 \
        build-essential \
        ca-certificates \
        cmake \
        curl \
        g++-mingw-w64-x86-64-posix \
        gcc-mingw-w64-x86-64-posix \
        git \
        libncurses-dev \
        libxml2-dev \
        ninja-build \
        nasm \
        pkg-config \
        python3 \
        unzip \
        zip \
        zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*

# Empty means the version in aeron/packaging/dependencies.
ARG SDL_VERSION=
ARG ZSTD_VERSION=
ARG FFMPEG_VERSION=
ARG SHADERCROSS_COMMIT=

FROM build-base AS host-tools

# build-sdl.sh clones SDL at aeron's pinned version, applies aeron's patches,
# and builds and installs it. aeron checks the SDL version even when it
# builds only the host tools.
COPY aeron/packaging/dependencies/apply-patches.sh /tmp/aeron/apply-patches.sh
COPY aeron/packaging/dependencies/build-sdl.sh /tmp/aeron/build-sdl.sh
COPY aeron/packaging/dependencies/sdl /tmp/aeron/sdl

RUN SDL_VERSION="${SDL_VERSION}" /tmp/aeron/build-sdl.sh \
        --source /deps/SDL --build /build/sdl-host /opt/tie-host \
        -DSDL_UNIX_CONSOLE_BUILD=ON

COPY aeron/packaging/dependencies/shadercross /tmp/aeron/shadercross

# DXC 1.9 requires glibc 2.38; keep the Debian 12-compatible 1.8 release.
ARG DXC_VERSION=1.8.2502
ARG DXC_LINUX_X64_ARCHIVE=linux_dxc_2025_02_20.x86_64.tar.gz
ARG DXC_LINUX_X64_SHA256=e0580d90dbf6053a783ddd8d5153285f0606e5deaad17a7a6452f03acdf88c71

ADD --checksum=sha256:${DXC_LINUX_X64_SHA256} \
    https://github.com/microsoft/DirectXShaderCompiler/releases/download/v${DXC_VERSION}/${DXC_LINUX_X64_ARCHIVE} \
    /tmp/dxc.tar.gz

RUN git clone https://github.com/libsdl-org/SDL_shadercross.git /deps/SDL_shadercross \
    && git -C /deps/SDL_shadercross checkout "${SHADERCROSS_COMMIT:-$(cat /tmp/aeron/shadercross/version)}" \
    && /tmp/aeron/apply-patches.sh /tmp/aeron/shadercross /deps/SDL_shadercross \
    && git -C /deps/SDL_shadercross submodule update --init --depth 1 \
        external/SPIRV-Cross \
    && mkdir -p \
        /deps/SDL_shadercross/external/DirectXShaderCompiler-binaries/linux \
    && tar -xzf /tmp/dxc.tar.gz \
        -C /deps/SDL_shadercross/external/DirectXShaderCompiler-binaries/linux \
    && cmake -S /deps/SDL_shadercross/external/SPIRV-Cross \
        -B /build/spirv-cross -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/opt/tie-host \
        -DSPIRV_CROSS_CLI=OFF \
        -DSPIRV_CROSS_ENABLE_TESTS=OFF \
        -DSPIRV_CROSS_SHARED=ON \
        -DSPIRV_CROSS_STATIC=OFF \
    && cmake --build /build/spirv-cross --parallel \
    && cmake --install /build/spirv-cross \
    && cmake -S /deps/SDL_shadercross -B /build/shadercross -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/opt/tie-host \
        -DCMAKE_PREFIX_PATH="/opt/tie-host" \
        -DDirectXShaderCompiler_ROOT=/deps/SDL_shadercross/external/DirectXShaderCompiler-binaries \
        -DSDLSHADERCROSS_CLI=ON \
        -DSDLSHADERCROSS_DXC=ON \
        -DSDLSHADERCROSS_INSTALL=ON \
        -DSDLSHADERCROSS_INSTALL_RUNTIME=OFF \
        -DSDLSHADERCROSS_SHARED=ON \
        -DSDLSHADERCROSS_STATIC=OFF \
        -DSDLSHADERCROSS_SPIRVCROSS_SHARED=ON \
        -DSDLSHADERCROSS_VENDORED=OFF \
    && cmake --build /build/shadercross --parallel \
    && cmake --install /build/shadercross \
    && cp /deps/SDL_shadercross/external/DirectXShaderCompiler-binaries/linux/lib/libdxcompiler.so \
        /deps/SDL_shadercross/external/DirectXShaderCompiler-binaries/linux/lib/libdxil.so \
        /opt/tie-host/lib/

# The Windows target dependencies build as independent stages so that a
# version bump only rebuilds the affected dependency and so that cold builds
# run concurrently.

FROM build-base AS sdl-windows

COPY cmake/toolchains/mingw-w64-x86_64.cmake /opt/tie-toolchain.cmake

# aeron's SDL patches fix the D3D12 backend: HDR swapchain compositions and
# descriptor heap overflows (aeron/packaging/dependencies/README.md).
COPY aeron/packaging/dependencies/apply-patches.sh /tmp/aeron/apply-patches.sh
COPY aeron/packaging/dependencies/build-sdl.sh /tmp/aeron/build-sdl.sh
COPY aeron/packaging/dependencies/sdl /tmp/aeron/sdl

RUN SDL_VERSION="${SDL_VERSION}" /tmp/aeron/build-sdl.sh \
        --source /deps/SDL --build /build/sdl-windows /opt/tie-windows \
        -DCMAKE_TOOLCHAIN_FILE=/opt/tie-toolchain.cmake

FROM build-base AS zstd-windows

COPY cmake/toolchains/mingw-w64-x86_64.cmake /opt/tie-toolchain.cmake
COPY aeron/packaging/dependencies/zstd /tmp/aeron/zstd

RUN git clone --branch "v${ZSTD_VERSION:-$(cat /tmp/aeron/zstd/version)}" --depth 1 \
        https://github.com/facebook/zstd.git /deps/zstd \
    && cmake -S /deps/zstd/build/cmake -B /build/zstd-windows -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/opt/tie-windows \
        -DCMAKE_TOOLCHAIN_FILE=/opt/tie-toolchain.cmake \
        -DZSTD_BUILD_PROGRAMS=OFF \
        -DZSTD_BUILD_SHARED=ON \
        -DZSTD_BUILD_STATIC=OFF \
        -DZSTD_BUILD_TESTS=OFF \
    && cmake --build /build/zstd-windows --parallel \
    && cmake --install /build/zstd-windows

FROM build-base AS ffmpeg-windows

COPY aeron/packaging/dependencies/ffmpeg /tmp/aeron/ffmpeg

RUN git clone --branch "n${FFMPEG_VERSION:-$(cat /tmp/aeron/ffmpeg/version)}" --depth 1 \
        https://github.com/FFmpeg/FFmpeg.git /deps/FFmpeg \
    && cd /deps/FFmpeg \
    && ./configure \
        --prefix=/opt/tie-windows \
        --target-os=mingw32 \
        --arch=x86_64 \
        --cross-prefix=x86_64-w64-mingw32- \
        --disable-autodetect \
        --disable-avdevice \
        --disable-avfilter \
        --disable-debug \
        --disable-doc \
        --disable-everything \
        --disable-network \
        --disable-programs \
        --disable-static \
        --enable-shared \
        --enable-decoder=vorbis \
        --enable-demuxer=ogg \
        --enable-w32threads \
    && make -j"$(nproc)" \
    && make install

FROM build-base AS midi-windows

ARG VCPKG_REF=2025.10.17

COPY packaging/common/fluidsynth-library-only.patch /tmp/fluidsynth-library-only.patch
COPY packaging/common/vcpkg-fluidsynth-library-only.patch /tmp/vcpkg-fluidsynth-library-only.patch

# The registry tag pins FluidSynth, SpeexDSP, GLib, and their transitive
# MinGW dependency graph as one reproducible unit.
# vcpkg's SpeexDSP MinGW recipe doubles the lib prefix even though its import
# library records libspeexdsp.dll as the runtime name.
RUN git clone --branch "${VCPKG_REF}" --depth 1 \
        https://github.com/microsoft/vcpkg.git /opt/vcpkg \
    && cp /tmp/fluidsynth-library-only.patch \
        /opt/vcpkg/ports/fluidsynth/fluidsynth-library-only.patch \
    && git -C /opt/vcpkg apply /tmp/vcpkg-fluidsynth-library-only.patch \
    && /opt/vcpkg/bootstrap-vcpkg.sh -disableMetrics \
    && /opt/vcpkg/vcpkg install fluidsynth speexdsp \
        --triplet x64-mingw-dynamic \
        --clean-after-build \
    && if [ -e /opt/vcpkg/installed/x64-mingw-dynamic/bin/liblibspeexdsp.dll ]; then \
        if [ -e /opt/vcpkg/installed/x64-mingw-dynamic/bin/libspeexdsp.dll ]; then \
            echo "Both SpeexDSP DLL names exist; refusing to overwrite libspeexdsp.dll" >&2; \
            exit 1; \
        fi; \
        mv /opt/vcpkg/installed/x64-mingw-dynamic/bin/liblibspeexdsp.dll \
            /opt/vcpkg/installed/x64-mingw-dynamic/bin/libspeexdsp.dll; \
    fi \
    && cmake -E copy_directory \
        /opt/vcpkg/installed/x64-mingw-dynamic /opt/tie-windows

FROM build-base AS winpix-windows

ARG WINPIX_VERSION=1.0.240308001
ARG WINPIX_NUPKG_SHA256=726acc93d6968e2146261a1e415521747d50ad69894c2b42b5d0d4c29fd66ec4

# SDL's D3D12 backend emits SDL_Push/PopGPUDebugGroup and
# SDL_InsertGPUDebugLabel through WinPixEventRuntime.dll, loaded at runtime.
# MIT-licensed since 1.0.240308001. Shipped with Debug packages only: Release
# builds compile the label calls out (AERON_GPU_DEBUG_LABELS), so the DLL is
# staged outside /opt/tie-windows to keep it clear of the wildcard DLL copy.
ADD --checksum=sha256:${WINPIX_NUPKG_SHA256} \
    https://globalcdn.nuget.org/packages/winpixeventruntime.${WINPIX_VERSION}.nupkg \
    /tmp/winpix.nupkg

RUN mkdir -p /deps/winpix /opt/winpix/bin \
    && unzip -q /tmp/winpix.nupkg -d /deps/winpix \
    && install -m 644 /deps/winpix/bin/x64/WinPixEventRuntime.dll \
        /opt/winpix/bin/

FROM build-base AS tie-host-tools

COPY --from=host-tools /opt/tie-host /opt/tie-host
COPY aeron /src/aeron

ENV LD_LIBRARY_PATH=/opt/tie-host/lib

RUN cmake -S /src/aeron -B /build/aeron-host -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/opt/tie-host \
        -DCMAKE_PREFIX_PATH=/opt/tie-host \
        -DAERON_HOST_TOOLS_ONLY=ON \
    && cmake --build /build/aeron-host --parallel \
    && cmake --install /build/aeron-host

# The Remastered importer's BC6H encoder is compiled by ISPC. ISPC's Linux release
# only writes Linux objects, so the Windows release runs under Wine.
FROM build-base AS ispc

RUN apt-get update && apt-get install -y --no-install-recommends \
        wine \
        wine64 \
    && rm -rf /var/lib/apt/lists/*

ARG ISPC_VERSION=1.30.0
ARG ISPC_WINDOWS_SHA256=e126a78fd15f12475bac6204f2536b3986e07973127e4f8e7336c3d304c4a69f

ADD --checksum=sha256:${ISPC_WINDOWS_SHA256} \
    https://github.com/ispc/ispc/releases/download/v${ISPC_VERSION}/ispc-v${ISPC_VERSION}-windows.zip \
    /tmp/ispc.zip

ENV WINEDEBUG=-all

# Wine reads the build's absolute paths as paths on its Z: drive, which is
# the root of the file system. The first run creates the Wine prefix.
RUN mkdir -p /tmp/ispc /opt/ispc \
    && unzip -q /tmp/ispc.zip -d /tmp/ispc \
    && cp -a /tmp/ispc/*/. /opt/ispc/ \
    && rm -rf /tmp/ispc /tmp/ispc.zip \
    && printf '#!/bin/sh\nexec wine /opt/ispc/bin/ispc.exe "$@"\n' > /usr/local/bin/ispc \
    && chmod +x /usr/local/bin/ispc \
    && ispc --version

# The ISPC texture compressor kernel takes minutes to compile, and it only
# changes with the two files copied here and the ISPC version. It has a stage
# of its own, so the build cache keeps it while the rest of the source
# changes.
FROM ispc AS ispc-kernel

COPY aeron/tools/imgbake/ispc_kernel.cmake /src/aeron/tools/imgbake/ispc_kernel.cmake
COPY aeron/third_party/ispc_texcomp/kernel.ispc /src/aeron/third_party/ispc_texcomp/kernel.ispc

RUN cmake -DISPC=/usr/local/bin/ispc -DSYSTEM=Windows -DPROCESSOR=x86_64 -DEXTENSION=.obj \
        -DOUT=/opt/ispc-kernel -P /src/aeron/tools/imgbake/ispc_kernel.cmake

FROM build-base AS tie-build

ARG TIE_BUILD_TYPE=Release
ARG TIE_VERSION=0.0.0-dev

COPY --from=tie-host-tools /opt/tie-host /opt/tie-host
COPY --from=sdl-windows /opt/tie-windows /opt/tie-windows
COPY --from=zstd-windows /opt/tie-windows /opt/tie-windows
COPY --from=ffmpeg-windows /opt/tie-windows /opt/tie-windows
COPY --from=midi-windows /opt/tie-windows /opt/tie-windows
COPY --from=sdl-windows /deps/SDL/LICENSE.txt /opt/tie-licenses/SDL3.txt
COPY --from=zstd-windows /deps/zstd/LICENSE /opt/tie-licenses/zstd.txt
COPY --from=ffmpeg-windows /deps/FFmpeg/COPYING.LGPLv2.1 /opt/tie-licenses/FFmpeg-LGPL-2.1.txt
COPY --from=midi-windows /opt/vcpkg/installed/x64-mingw-dynamic/share/fluidsynth/copyright \
    /opt/tie-licenses/FluidSynth-LGPL-2.1.txt
COPY --from=midi-windows /opt/vcpkg/installed/x64-mingw-dynamic/share/speexdsp/copyright \
    /opt/tie-licenses/SpeexDSP-BSD-3-Clause.txt
COPY --from=winpix-windows /opt/winpix /opt/winpix
COPY --from=ispc-kernel /opt/ispc-kernel /opt/ispc-kernel
COPY --from=winpix-windows /deps/winpix/license.txt /opt/tie-licenses/WinPixEventRuntime.txt
COPY --from=winpix-windows /deps/winpix/ThirdPartyNotices.txt /opt/tie-licenses/WinPixEventRuntime-ThirdPartyNotices.txt
COPY cmake/toolchains/mingw-w64-x86_64.cmake /opt/tie-toolchain.cmake
COPY CMakeLists.txt /src/CMakeLists.txt
COPY README.md /src/README.md
COPY aeron /src/aeron
COPY cmake /src/cmake
COPY resources /src/resources
COPY shaders /src/shaders
COPY src /src/src
COPY tools /src/tools

ENV LD_LIBRARY_PATH=/opt/tie-host/lib

RUN case "${TIE_BUILD_TYPE}" in \
        Release) tie_debug_ui=OFF ;; \
        Debug) tie_debug_ui=ON ;; \
        *) echo "TIE_BUILD_TYPE must be Release or Debug" >&2; exit 2 ;; \
    esac \
    && cmake -S /src -B /build/tie -G Ninja \
        -DCMAKE_BUILD_TYPE="${TIE_BUILD_TYPE}" \
        -DCMAKE_TOOLCHAIN_FILE=/opt/tie-toolchain.cmake \
        -DAERON_FSR3_SHADERGEN_EXECUTABLE=/opt/tie-host/bin/aeron_fsr3_shadergen \
        -DAERON_SHADERCROSS_EXECUTABLE=/opt/tie-host/bin/shadercross \
        -DAERON_XR=OFF \
        -DENABLE_ASAN=OFF \
        -DENABLE_FLUIDSYNTH=ON \
        -DENABLE_NUKED_SC55=ON \
        -DAERON_ISPC_KERNEL_DIR=/opt/ispc-kernel \
        -DTIE_BUILD_TOOLS=ON \
        -DTIE_ENABLE_DEBUG_UI="${tie_debug_ui}" \
        -DTIE_VERSION="${TIE_VERSION}" \
    && cmake --build /build/tie --target tie --parallel

RUN mkdir -p /build/package/tie-windows-x86_64/licenses \
        /build/package/tie-windows-x86_64/shaders \
    && cp /build/tie/OpenTIE.exe /build/package/tie-windows-x86_64/ \
    && cp /build/tie/shaders/*.dxil /build/tie/shaders/*.spv \
        /build/package/tie-windows-x86_64/shaders/ \
    && cp -a /build/tie/resources /build/package/tie-windows-x86_64/ \
    && cp /src/README.md \
        /build/package/tie-windows-x86_64/README.md \
    && cp /src/src/landru/LICENSE \
        /build/package/tie-windows-x86_64/licenses/Landru-GPL-3.0.txt \
    && cp /src/src/imuse/LICENSE \
        /build/package/tie-windows-x86_64/licenses/iMUSE-GPL-3.0.txt \
    && cp /src/src/imuse/third_party/nuked-opl3-fast/LICENSE \
        /build/package/tie-windows-x86_64/licenses/Nuked-OPL3-LGPL-2.1.txt \
    && cp /src/src/imuse/third_party/nuked-sc55/LICENSE \
        /build/package/tie-windows-x86_64/licenses/Nuked-SC55.txt \
    && cp /opt/tie-licenses/SDL3.txt \
        /build/package/tie-windows-x86_64/licenses/SDL3.txt \
    && cp /opt/tie-licenses/zstd.txt \
        /build/package/tie-windows-x86_64/licenses/zstd.txt \
    && cp /opt/tie-licenses/FFmpeg-LGPL-2.1.txt \
        /build/package/tie-windows-x86_64/licenses/FFmpeg-LGPL-2.1.txt \
    && cp /opt/tie-licenses/FluidSynth-LGPL-2.1.txt \
        /build/package/tie-windows-x86_64/licenses/FluidSynth-LGPL-2.1.txt \
    && cp /opt/tie-licenses/SpeexDSP-BSD-3-Clause.txt \
        /build/package/tie-windows-x86_64/licenses/SpeexDSP-BSD-3-Clause.txt \
    && cp /src/aeron/third_party/oidn-weights/LICENSE.Apache-2.0.txt \
        /build/package/tie-windows-x86_64/licenses/Open-Image-Denoise-weights-Apache-2.0.txt \
    && cp -L /usr/share/doc/gcc-mingw-w64-x86-64-posix-runtime/copyright \
        /build/package/tie-windows-x86_64/licenses/GCC-MinGW-w64.txt \
    && cp -L /usr/share/doc/mingw-w64-x86-64-dev/copyright \
        /build/package/tie-windows-x86_64/licenses/MinGW-w64.txt \
    && cp /opt/tie-windows/bin/*.dll /build/package/tie-windows-x86_64/ \
    && cp "$(x86_64-w64-mingw32-g++ -print-file-name=libgcc_s_seh-1.dll)" \
        /build/package/tie-windows-x86_64/ \
    && cp "$(x86_64-w64-mingw32-g++ -print-file-name=libstdc++-6.dll)" \
        /build/package/tie-windows-x86_64/ \
    && cp "$(x86_64-w64-mingw32-g++ -print-file-name=libwinpthread-1.dll)" \
        /build/package/tie-windows-x86_64/ \
    && if [ "${TIE_BUILD_TYPE}" = Debug ]; then \
        cp /opt/winpix/bin/WinPixEventRuntime.dll \
            /build/package/tie-windows-x86_64/ \
        && cp /opt/tie-licenses/WinPixEventRuntime.txt \
            /build/package/tie-windows-x86_64/licenses/WinPixEventRuntime.txt \
        && cp /opt/tie-licenses/WinPixEventRuntime-ThirdPartyNotices.txt \
            /build/package/tie-windows-x86_64/licenses/WinPixEventRuntime-ThirdPartyNotices.txt; \
    fi

RUN if [ "${TIE_BUILD_TYPE}" = Debug ]; then \
        artifact_variant=debug; \
    else \
        artifact_variant=release; \
    fi \
    && package_name="opentie-${TIE_VERSION}-windows-x86_64-${artifact_variant}" \
    && mv /build/package/tie-windows-x86_64 "/build/package/${package_name}" \
    && find "/build/package/${package_name}" \
        -exec touch -h -d "@315532800" {} + \
    && mkdir -p /build/artifacts \
    && cd /build/package \
    && find "${package_name}" -print > /tmp/tie-windows-files \
    && LC_ALL=C sort -o /tmp/tie-windows-files /tmp/tie-windows-files \
    && TZ=UTC zip -X -9 -q "/build/artifacts/${package_name}.zip" \
        -@ < /tmp/tie-windows-files

FROM scratch AS artifact
COPY --from=tie-build /build/artifacts/ /
