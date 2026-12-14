#! The image of the Linux, Windows and web builds (.github/workflows/build.yml), built again only when this file changes; Ubuntu 22.04 has glibc 2.35, so the Linux executables run on older distributions too.
FROM ubuntu:22.04
LABEL org.opencontainers.image.source=https://github.com/Ka1serM/Rendavia

#! checkout needs git, get-cmake unzip, emsdk xz-utils, the deploy brotli, rsync and ssh, and SDL Wayland, xkbcommon, EGL and PulseAudio.
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        git make diffutils python3 xz-utils zstd ccache curl ca-certificates gnupg \
        pkg-config libwayland-dev libxkbcommon-dev libegl-dev libpulse-dev \
        brotli rsync openssh-client unzip zip \
    && rm -rf /var/lib/apt/lists/*

#! LLVM 22 from LLVM's own packages: Clang, LLD, libc++, compiler-rt and libunwind.
ARG LLVM_VERSION=22
RUN curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key | gpg --dearmor -o /usr/share/keyrings/llvm.gpg \
    && echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] http://apt.llvm.org/jammy/ llvm-toolchain-jammy-${LLVM_VERSION} main" \
        > /etc/apt/sources.list.d/llvm.list \
    && apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        clang-${LLVM_VERSION} lld-${LLVM_VERSION} llvm-${LLVM_VERSION} libc++-${LLVM_VERSION}-dev \
        libc++abi-${LLVM_VERSION}-dev libclang-rt-${LLVM_VERSION}-dev libunwind-${LLVM_VERSION}-dev \
    && rm -rf /var/lib/apt/lists/*

#! llvm-mingw: Clang, LLD and libc++ for the Windows executable.
ARG LLVM_MINGW_VERSION=20261020
RUN curl -fsSL "https://github.com/mstorsjo/llvm-mingw/releases/download/${LLVM_MINGW_VERSION}/llvm-mingw-${LLVM_MINGW_VERSION}-ucrt-ubuntu-22.04-x86_64.tar.xz" \
        | tar -xJ -C /opt && mv /opt/llvm-mingw-* /opt/llvm-mingw

#! The cross builds compile their host tools with cc.
ENV PATH=/usr/lib/llvm-${LLVM_VERSION}/bin:/opt/llvm-mingw/bin:$PATH
RUN ln -s /usr/lib/llvm-${LLVM_VERSION}/bin/clang /usr/bin/cc && ln -s /usr/lib/llvm-${LLVM_VERSION}/bin/clang++ /usr/bin/c++

#! The workspace belongs to another user than the jobs, and git refuses such a repository by default.
RUN git config --system --add safe.directory '*'

ENV CC=clang CXX=clang++
