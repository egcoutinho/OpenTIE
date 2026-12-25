# Microsoft's Linux DXC release binaries are available for x86-64 only.
ARG TIE_BUILD_PLATFORM=linux/amd64

FROM --platform=${TIE_BUILD_PLATFORM} debian:bookworm-slim AS build-base

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential \
        ca-certificates \
        cmake \
        autoconf \
        automake \
        file \
        git \
        libasound2-dev \
        libdbus-1-dev \
        libdecor-0-dev \
        libdrm-dev \
        libegl1-mesa-dev \
        libgbm-dev \
        libglib2.0-dev \
        libgl-dev \
        libibus-1.0-dev \
        libtool \
        libncurses-dev \
        libpipewire-0.3-dev \
        libpulse-dev \
        libudev-dev \
        liburing-dev \
        libvulkan-dev \
        libwayland-dev \
        libx11-dev \
        libxcursor-dev \
        libxext-dev \
        libxfixes-dev \
        libxi-dev \
        libxkbcommon-dev \
        libxml2-dev \
        libxrandr-dev \
        libxss-dev \
        libxtst-dev \
        nasm \
        ninja-build \
        patchelf \
        pkg-config \
        python3 \
        wayland-protocols \
        xz-utils \
        zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*

# Empty means the version in aeron/packaging/dependencies.
ARG SDL_VERSION=
ARG ZSTD_VERSION=
ARG FFMPEG_VERSION=
ARG SHADERCROSS_COMMIT=
ARG FLUIDSYNTH_VERSION=2.4.8
ARG SPEEXDSP_VERSION=1.2.1

# The dependencies build as independent stages so that a version bump only
# rebuilds the affected dependency and so that cold builds run concurrently.

FROM build-base AS sdl-build

# build-sdl.sh clones SDL at aeron's pinned version, applies aeron's patches,
# and builds and installs it.
COPY aeron/packaging/dependencies/apply-patches.sh /tmp/aeron/apply-patches.sh
COPY aeron/packaging/dependencies/build-sdl.sh /tmp/aeron/build-sdl.sh
COPY aeron/packaging/dependencies/sdl /tmp/aeron/sdl

RUN SDL_VERSION="${SDL_VERSION}" /tmp/aeron/build-sdl.sh \
        --source /deps/SDL --build /build/sdl /opt/tie-linux

FROM build-base AS zstd-build

COPY aeron/packaging/dependencies/zstd /tmp/aeron/zstd

RUN git clone --branch "v${ZSTD_VERSION:-$(cat /tmp/aeron/zstd/version)}" --depth 1 \
        https://github.com/facebook/zstd.git /deps/zstd \
    && cmake -S /deps/zstd/build/cmake -B /build/zstd -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/opt/tie-linux \
        -DZSTD_BUILD_PROGRAMS=OFF \
        -DZSTD_BUILD_SHARED=ON \
        -DZSTD_BUILD_STATIC=OFF \
        -DZSTD_BUILD_TESTS=OFF \
    && cmake --build /build/zstd --parallel \
    && cmake --install /build/zstd

FROM build-base AS ffmpeg-build

COPY aeron/packaging/dependencies/ffmpeg /tmp/aeron/ffmpeg

RUN git clone --branch "n${FFMPEG_VERSION:-$(cat /tmp/aeron/ffmpeg/version)}" --depth 1 \
        https://github.com/FFmpeg/FFmpeg.git /deps/FFmpeg \
    && cd /deps/FFmpeg \
    && ./configure \
        --prefix=/opt/tie-linux \
        --disable-autodetect \
        --disable-avdevice \
        --disable-avfilter \
        --disable-debug \
        --disable-doc \
        --disable-everything \
        --disable-network \
        --disable-programs \
        --disable-static \
        --enable-decoder=vorbis \
        --enable-demuxer=ogg \
        --enable-pic \
        --enable-pthreads \
        --enable-shared \
    && make -j"$(nproc)" \
    && make install

FROM build-base AS speexdsp-build

RUN git clone --branch "SpeexDSP-${SPEEXDSP_VERSION}" --depth 1 \
        https://github.com/xiph/speexdsp.git /deps/speexdsp \
    && cd /deps/speexdsp \
    && ./autogen.sh \
    && ./configure \
        --prefix=/opt/tie-linux \
        --disable-static \
        --enable-shared \
    && make -j"$(nproc)" \
    && make install

FROM build-base AS fluidsynth-build

RUN git clone --branch "v${FLUIDSYNTH_VERSION}" --depth 1 \
        https://github.com/FluidSynth/fluidsynth.git /deps/fluidsynth \
    && cmake -S /deps/fluidsynth -B /build/fluidsynth -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/opt/tie-linux \
        -DBUILD_SHARED_LIBS=ON \
        -Denable-alsa=OFF \
        -Denable-aufile=OFF \
        -Denable-dbus=OFF \
        -Denable-ipv6=OFF \
        -Denable-jack=OFF \
        -Denable-ladspa=OFF \
        -Denable-libinstpatch=OFF \
        -Denable-libsndfile=OFF \
        -Denable-midishare=OFF \
        -Denable-network=OFF \
        -Denable-openmp=OFF \
        -Denable-oss=OFF \
        -Denable-pipewire=OFF \
        -Denable-pulseaudio=OFF \
        -Denable-readline=OFF \
        -Denable-sdl2=OFF \
        -Denable-sdl3=OFF \
        -Denable-systemd=OFF \
    && cmake --build /build/fluidsynth --parallel \
    && cmake --install /build/fluidsynth

FROM build-base AS shader-tools

COPY aeron/packaging/dependencies/apply-patches.sh /tmp/aeron/apply-patches.sh
COPY aeron/packaging/dependencies/shadercross /tmp/aeron/shadercross

# DXC 1.9 requires glibc 2.38; keep the Debian 12-compatible 1.8 release.
ARG DXC_VERSION=1.8.2502
ARG DXC_LINUX_X64_ARCHIVE=linux_dxc_2025_02_20.x86_64.tar.gz
ARG DXC_LINUX_X64_SHA256=e0580d90dbf6053a783ddd8d5153285f0606e5deaad17a7a6452f03acdf88c71

ADD --checksum=sha256:${DXC_LINUX_X64_SHA256} \
    https://github.com/microsoft/DirectXShaderCompiler/releases/download/v${DXC_VERSION}/${DXC_LINUX_X64_ARCHIVE} \
    /tmp/dxc.tar.gz

# shadercross links SDL but needs neither zstd nor FFmpeg.
COPY --from=sdl-build /opt/tie-linux /opt/tie-linux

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
        -DCMAKE_INSTALL_PREFIX=/opt/tie-tools \
        -DSPIRV_CROSS_CLI=OFF \
        -DSPIRV_CROSS_ENABLE_TESTS=OFF \
        -DSPIRV_CROSS_SHARED=ON \
        -DSPIRV_CROSS_STATIC=OFF \
    && cmake --build /build/spirv-cross --parallel \
    && cmake --install /build/spirv-cross \
    && cmake -S /deps/SDL_shadercross -B /build/shadercross -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/opt/tie-tools \
        -DCMAKE_PREFIX_PATH="/opt/tie-linux;/opt/tie-tools" \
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
        /opt/tie-tools/lib/

# The Remastered importer's BC6H encoder is compiled by ISPC.
FROM build-base AS ispc

ARG ISPC_VERSION=1.30.0
ARG ISPC_LINUX_X64_SHA256=63e7d61037849fa1ed644f0398d21740ee9f880b9bf81f017c65eebe1d42c02b

ADD --checksum=sha256:${ISPC_LINUX_X64_SHA256} \
    https://github.com/ispc/ispc/releases/download/v${ISPC_VERSION}/ispc-v${ISPC_VERSION}-linux.tar.gz \
    /tmp/ispc.tar.gz

RUN mkdir -p /opt/ispc \
    && tar -xzf /tmp/ispc.tar.gz -C /opt/ispc --strip-components=1 \
    && /opt/ispc/bin/ispc --version

# The ISPC texture compressor kernel takes minutes to compile, and it only
# changes with the two files copied here and the ISPC version. It has a stage
# of its own, so the build cache keeps it while the rest of the source
# changes.
FROM ispc AS ispc-kernel

COPY aeron/tools/imgbake/ispc_kernel.cmake /src/aeron/tools/imgbake/ispc_kernel.cmake
COPY aeron/third_party/ispc_texcomp/kernel.ispc /src/aeron/third_party/ispc_texcomp/kernel.ispc

RUN cmake -DISPC=/opt/ispc/bin/ispc -DSYSTEM=Linux -DPROCESSOR=x86_64 -DEXTENSION=.o \
        -DOUT=/opt/ispc-kernel -P /src/aeron/tools/imgbake/ispc_kernel.cmake

FROM build-base AS tie-build

ARG TIE_BUILD_TYPE=Release
ARG TIE_VERSION=0.0.0-dev

COPY --from=sdl-build /opt/tie-linux /opt/tie-linux
COPY --from=zstd-build /opt/tie-linux /opt/tie-linux
COPY --from=ffmpeg-build /opt/tie-linux /opt/tie-linux
COPY --from=fluidsynth-build /opt/tie-linux /opt/tie-linux
COPY --from=speexdsp-build /opt/tie-linux /opt/tie-linux
COPY --from=sdl-build /deps/SDL/LICENSE.txt /opt/tie-licenses/SDL3.txt
COPY --from=zstd-build /deps/zstd/LICENSE /opt/tie-licenses/zstd.txt
COPY --from=ffmpeg-build /deps/FFmpeg/COPYING.LGPLv2.1 /opt/tie-licenses/FFmpeg-LGPL-2.1.txt
COPY --from=fluidsynth-build /deps/fluidsynth/LICENSE /opt/tie-licenses/FluidSynth-LGPL-2.1.txt
COPY --from=speexdsp-build /deps/speexdsp/COPYING /opt/tie-licenses/SpeexDSP-BSD-3-Clause.txt
COPY --from=shader-tools /opt/tie-tools /opt/tie-tools
COPY --from=ispc-kernel /opt/ispc-kernel /opt/ispc-kernel
COPY CMakeLists.txt /src/CMakeLists.txt
COPY README.md /src/README.md
COPY aeron /src/aeron
COPY cmake /src/cmake
COPY resources /src/resources
COPY shaders /src/shaders
COPY src /src/src
COPY tools /src/tools

ENV LD_LIBRARY_PATH=/opt/tie-tools/lib:/opt/tie-linux/lib
ENV PKG_CONFIG_PATH=/opt/tie-linux/lib/pkgconfig

RUN case "${TIE_BUILD_TYPE}" in \
        Release) tie_debug_ui=OFF ;; \
        Debug) tie_debug_ui=ON ;; \
        *) echo "TIE_BUILD_TYPE must be Release or Debug" >&2; exit 2 ;; \
    esac \
    && cmake -S /src -B /build/tie -G Ninja \
        -DCMAKE_BUILD_TYPE="${TIE_BUILD_TYPE}" \
        -DCMAKE_PREFIX_PATH=/opt/tie-linux \
        -DAERON_SHADERCROSS_EXECUTABLE=/opt/tie-tools/bin/shadercross \
        -DAERON_XR=OFF \
        -DENABLE_ASAN=OFF \
        -DENABLE_FLUIDSYNTH=ON \
        -DENABLE_NUKED_SC55=ON \
        -DAERON_ISPC_KERNEL_DIR=/opt/ispc-kernel \
        -DTIE_BUILD_TOOLS=ON \
        -DTIE_ENABLE_DEBUG_UI="${tie_debug_ui}" \
        -DTIE_VERSION="${TIE_VERSION}" \
    && cmake --build /build/tie --target tie --parallel

RUN mkdir -p /build/package/tie-linux-x86_64/licenses \
        /build/package/tie-linux-x86_64/lib \
        /build/package/tie-linux-x86_64/shaders \
    && cp /build/tie/OpenTIE /build/package/tie-linux-x86_64/ \
    && cp /build/tie/shaders/*.spv \
        /build/package/tie-linux-x86_64/shaders/ \
    && cp -a /build/tie/resources /build/package/tie-linux-x86_64/ \
    && cp /src/README.md \
        /build/package/tie-linux-x86_64/README.md \
    && cp /src/src/landru/LICENSE \
        /build/package/tie-linux-x86_64/licenses/Landru-GPL-3.0.txt \
    && cp /src/src/imuse/LICENSE \
        /build/package/tie-linux-x86_64/licenses/iMUSE-GPL-3.0.txt \
    && cp /src/src/imuse/third_party/nuked-opl3-fast/LICENSE \
        /build/package/tie-linux-x86_64/licenses/Nuked-OPL3-LGPL-2.1.txt \
    && cp /src/src/imuse/third_party/nuked-sc55/LICENSE \
        /build/package/tie-linux-x86_64/licenses/Nuked-SC55.txt \
    && cp /opt/tie-licenses/SDL3.txt \
        /build/package/tie-linux-x86_64/licenses/SDL3.txt \
    && cp /opt/tie-licenses/zstd.txt \
        /build/package/tie-linux-x86_64/licenses/zstd.txt \
    && cp /opt/tie-licenses/FFmpeg-LGPL-2.1.txt \
        /build/package/tie-linux-x86_64/licenses/FFmpeg-LGPL-2.1.txt \
    && cp /opt/tie-licenses/FluidSynth-LGPL-2.1.txt \
        /build/package/tie-linux-x86_64/licenses/FluidSynth-LGPL-2.1.txt \
    && cp /opt/tie-licenses/SpeexDSP-BSD-3-Clause.txt \
        /build/package/tie-linux-x86_64/licenses/SpeexDSP-BSD-3-Clause.txt \
    && cp /src/aeron/third_party/oidn-weights/LICENSE.Apache-2.0.txt \
        /build/package/tie-linux-x86_64/licenses/Open-Image-Denoise-weights-Apache-2.0.txt \
    && cp -L /opt/tie-linux/lib/libSDL3.so.0 \
        /build/package/tie-linux-x86_64/lib/ \
    && cp -L /opt/tie-linux/lib/libavcodec.so.62 \
        /build/package/tie-linux-x86_64/lib/ \
    && cp -L /opt/tie-linux/lib/libavformat.so.62 \
        /build/package/tie-linux-x86_64/lib/ \
    && cp -L /opt/tie-linux/lib/libavutil.so.60 \
        /build/package/tie-linux-x86_64/lib/ \
    && cp -L /opt/tie-linux/lib/libswresample.so.6 \
        /build/package/tie-linux-x86_64/lib/ \
    && cp -L /opt/tie-linux/lib/libswscale.so.9 \
        /build/package/tie-linux-x86_64/lib/ \
    && cp -L /opt/tie-linux/lib/libzstd.so.1 \
        /build/package/tie-linux-x86_64/lib/ \
    && cp -L /opt/tie-linux/lib/libfluidsynth.so.3 \
        /build/package/tie-linux-x86_64/lib/ \
    && cp -L /opt/tie-linux/lib/libspeexdsp.so.1 \
        /build/package/tie-linux-x86_64/lib/ \
    && patchelf --set-rpath '$ORIGIN/lib' \
        /build/package/tie-linux-x86_64/OpenTIE \
    && for library in /build/package/tie-linux-x86_64/lib/*.so*; do \
        patchelf --set-rpath '$ORIGIN' "$library"; \
    done

RUN if [ "${TIE_BUILD_TYPE}" = Debug ]; then \
        artifact_variant=debug; \
    else \
        artifact_variant=release; \
    fi \
    && package_name="opentie-${TIE_VERSION}-linux-x86_64-${artifact_variant}" \
    && mv /build/package/tie-linux-x86_64 "/build/package/${package_name}" \
    && mkdir -p /build/artifacts \
    && tar \
        --sort=name \
        --mtime="@0" \
        --owner=0 \
        --group=0 \
        --numeric-owner \
        -C /build/package \
        -cJf "/build/artifacts/${package_name}.tar.xz" \
        "${package_name}"

FROM scratch AS artifact
COPY --from=tie-build /build/artifacts/ /
