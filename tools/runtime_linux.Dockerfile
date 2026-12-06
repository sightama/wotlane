# ABOUTME: The image tools/build_runtime_linux.sh builds the native game in for x86-64 Linux (the server's copy of a world fight runs
# ABOUTME: this build on the VM): Debian 12 with the compiler, CMake, Ninja and the X11/GL/ALSA headers raylib compiles against.
FROM debian:bookworm
RUN apt-get update && apt-get install -y --no-install-recommends \
        cmake ninja-build g++ make pkg-config python3 git ca-certificates \
        libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl1-mesa-dev libasound2-dev \
    && rm -rf /var/lib/apt/lists/*
