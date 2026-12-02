# Build environment for Yabause Wii U.
#
# devkitPro's devkitPPC image ships the Wii U toolchain (devkitPPC, wut, wut-tools with wuhbtool and elf2rpl).
# Python with Pillow 11 draws the Wii U Menu art (wiiu/art/make_art.py; it needs Pillow 10.1 or later).
#
# From the repo root:
#   docker build -t yabause-wiiu wiiu
#   docker run --rm -v "$PWD":/src yabause-wiiu wiiu/build-wiiu.sh
# devkitPPC image of 2026-10-16 (devkitPPC r51, GCC 16.2), the toolchain 0.9.15-Exp1 was built with
FROM devkitpro/devkitppc@sha256:d50f8a886f2ce1d3c22685a774afb0845379876b47d9b41a9b729f4f63a54813

RUN apt-get update \
 && apt-get install -y --no-install-recommends make python3 python3-pip \
 && rm -rf /var/lib/apt/lists/* \
 && python3 -m pip install --no-cache-dir --break-system-packages pillow==11.0.0

ENV DEVKITPRO=/opt/devkitpro \
    DEVKITPPC=/opt/devkitpro/devkitPPC
ENV PATH=${DEVKITPRO}/tools/bin:${DEVKITPPC}/bin:${PATH}

WORKDIR /src
