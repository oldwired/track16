# Cross toolchain for the device application platform (SP-16 hardware):
#   ARMv7-A Cortex-A9, armel (soft-float ABI, loader /lib/ld-linux.so.3), glibc 2.13.
#
# Stage 1 builds a sysroot from Debian wheezy (eglibc 2.13, armel) with the -dev packages a JUCE app needs.
# Stage 2 builds binutils + GCC 11 against that sysroot, so libstdc++/libgcc never reference symbols newer than 2.13.
# Link your app dynamically (the emulator's hardware shim is an LD_PRELOAD library) with
# -static-libstdc++ -static-libgcc (the firmware's own libstdc++ is GCC 4.6's).

# Pinned by digest (the multi-arch index of debian:bookworm-slim, 2026-11-27): everything below is compiled by, or
# linked into the app from, what this image and its apt sources hold. To update: docker buildx imagetools inspect
# debian:bookworm-slim, then rebuild and check a unit build. (Its apt packages are signature-checked by apt but not
# version-pinned.)
ARG DEBIAN=debian:bookworm-slim@sha256:e67eeead736ff7bbe258ef088bff683635c561b1fcfefad0806c1df4ab49ce0e

FROM ${DEBIAN} AS sysroot
RUN apt-get update && apt-get install -y --no-install-recommends debootstrap ca-certificates gpgv debian-archive-keyring \
 && rm -rf /var/lib/apt/lists/*
# Wheezy is archived and its signing keys have expired, but the signatures still verify against the retired keys that
# debian-archive-keyring keeps (debian-archive-removed-keys.gpg; debootstrap accepts a valid signature by an expired
# key). The chain: Release (signature, and the SHA-256 pinned below, checked on the copy debootstrap used) → the
# Packages index (SHA-256 in Release) → every .deb (SHA-256 in Packages), both checked by debootstrap itself. HTTPS
# only for transport privacy. --foreign only unpacks, never runs ARM code.
ARG WHEEZY_RELEASE_SHA256=bf3b1df44c6b8a752c270c22b0057af6fcb301b814f9c594e249f86ccaec6a63
RUN debootstrap --arch=armel --foreign --variant=minbase --keyring=/usr/share/keyrings/debian-archive-removed-keys.gpg \
      --include=libc6-dev,linux-libc-dev,libasound2-dev,libx11-dev,libxext-dev,libxrandr-dev,libxrender-dev,libxinerama-dev,libxcursor-dev,libfreetype6-dev,libfontconfig1-dev,zlib1g-dev \
      wheezy /sysroot https://archive.debian.org/debian \
 && echo "$WHEEZY_RELEASE_SHA256  /sysroot/var/lib/apt/lists/archive.debian.org_debian_dists_wheezy_Release" | sha256sum -c - \
 && for deb in /sysroot/var/cache/apt/archives/*.deb; do dpkg-deb -x "$deb" /sysroot; done \
 && rm -rf /sysroot/var/cache/apt/archives/*.deb /sysroot/debootstrap
# Absolute symlinks (e.g. libm.so -> /lib/arm-linux-gnueabi/libm.so.6) must point inside the sysroot.
RUN cd /sysroot && find . -type l | while read -r link; do \
      target=$(readlink "$link"); case "$target" in /*) \
        ln -sfn "$(realpath -m --relative-to="/sysroot/$(dirname "$link")" "/sysroot$target")" "$link";; esac; done

FROM ${DEBIAN} AS gcc
ARG BINUTILS=2.40
ARG GCC=11.4.0
# SHA-256 of the release tarballs, checked against the maintainers' .sig files when pinned (binutils: Nick Clifton,
# gcc: Jakub Jelinek, both in ftp.gnu.org's gnu-keyring.gpg). A version change needs new values.
ARG BINUTILS_SHA256=0f8a4c272d7f17f369ded10a4aca28b8e304828e95526da482b0ccc4dfc9d8e1
ARG GCC_SHA256=3f2db222b007e8a4a23cd5ba56726ef08e8b1f1eb2055ee72c1402cea73a8dd9
RUN apt-get update && apt-get install -y --no-install-recommends build-essential wget ca-certificates xz-utils bison flex \
      texinfo libgmp-dev libmpfr-dev libmpc-dev file && rm -rf /var/lib/apt/lists/*
COPY --from=sysroot /sysroot /opt/sp16/sysroot
WORKDIR /src
RUN wget -q https://ftp.gnu.org/gnu/binutils/binutils-${BINUTILS}.tar.xz https://ftp.gnu.org/gnu/gcc/gcc-${GCC}/gcc-${GCC}.tar.xz \
 && printf '%s  %s\n' "$BINUTILS_SHA256" binutils-${BINUTILS}.tar.xz "$GCC_SHA256" gcc-${GCC}.tar.xz | sha256sum -c - \
 && tar xf binutils-${BINUTILS}.tar.xz && tar xf gcc-${GCC}.tar.xz && rm *.tar.xz
ENV TARGET=arm-linux-gnueabi PREFIX=/opt/sp16/toolchain SYSROOT=/opt/sp16/sysroot
RUN mkdir build-binutils && cd build-binutils \
 && ../binutils-${BINUTILS}/configure --target=$TARGET --prefix=$PREFIX --with-sysroot=$SYSROOT --disable-nls \
      --disable-werror --disable-multilib --enable-multiarch \
 && make -j"$(nproc)" && make install && cd .. && rm -rf build-binutils
ENV PATH=/opt/sp16/toolchain/bin:$PATH
RUN mkdir build-gcc && cd build-gcc \
 && ../gcc-${GCC}/configure --target=$TARGET --prefix=$PREFIX --with-sysroot=$SYSROOT \
      --enable-languages=c,c++ --disable-multilib --enable-multiarch \
      --with-arch=armv7-a --with-tune=cortex-a9 --with-fpu=neon --with-float=softfp --with-mode=thumb \
      --with-glibc-version=2.13 --enable-threads=posix --enable-__cxa_atexit --enable-shared \
      --disable-libsanitizer --disable-libgomp --disable-libquadmath --disable-libssp --disable-libitm \
      --disable-libatomic --disable-libvtv --disable-nls --disable-bootstrap \
 && make -j"$(nproc)" && make install-strip && cd .. && rm -rf build-gcc

FROM ${DEBIAN}
# g++ and the *native* -dev packages are for JUCE's helper tool (juceaide), which JUCE builds for the build machine
# (it compiles the JUCE GUI modules) when cross-compiling. The target's own libraries come from /opt/sp16/sysroot.
RUN apt-get update && apt-get install -y --no-install-recommends make cmake ninja-build pkg-config file python3 \
      g++ git ca-certificates libgmp10 libmpfr6 libmpc3 \
      libx11-dev libxext-dev libxrandr-dev libxinerama-dev libxcursor-dev libxrender-dev libxcomposite-dev \
      libfreetype-dev libfontconfig1-dev && rm -rf /var/lib/apt/lists/*
COPY --from=gcc /opt/sp16 /opt/sp16
COPY cross.cmake /opt/sp16/cross.cmake
COPY check-glibc.sh /usr/local/bin/sp16-check-glibc
COPY sp16-pkg-config /usr/local/bin/sp16-pkg-config
RUN chmod +x /usr/local/bin/sp16-check-glibc /usr/local/bin/sp16-pkg-config

# JUCE 8 needs FreeType >= 2.10 (FT_Outline_EmboldenXY, FT_Set_Default_Properties); the wheezy sysroot has 2.4.9.
# Build a current FreeType statically into the sysroot, replacing the old headers, .pc and dev symlink. The old
# libfreetype.so.6 stays: libfontconfig links against it, and it is what the device ships at run time.
ARG FREETYPE=2.13.3
# Checked against Werner Lemberg's .sig (key E30674707856409FF1948010BE6C3AAC63AD8E3F) and SourceForge's listed SHA-256.
ARG FREETYPE_SHA256=0550350666d427c74daeb85d5ac7bb353acba5f76956395995311a9c6f063289
RUN apt-get update && apt-get install -y --no-install-recommends wget xz-utils && rm -rf /var/lib/apt/lists/* \
 && export PATH=/opt/sp16/toolchain/bin:$PATH \
 && cd /tmp && wget -q https://download.savannah.gnu.org/releases/freetype/freetype-${FREETYPE}.tar.xz \
 && echo "$FREETYPE_SHA256  freetype-${FREETYPE}.tar.xz" | sha256sum -c - \
 && tar xf freetype-${FREETYPE}.tar.xz && cd freetype-${FREETYPE} \
 && ./configure --build="$(./builds/unix/config.guess)" --host=arm-linux-gnueabi \
      --prefix=/usr --libdir=/usr/lib/arm-linux-gnueabi \
      --enable-static --disable-shared --with-zlib=no --with-bzip2=no --with-png=no --with-harfbuzz=no --with-brotli=no \
      CC=arm-linux-gnueabi-gcc CFLAGS="-O2 -fPIC -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp" \
 && make -j"$(nproc)" \
 && rm -rf /opt/sp16/sysroot/usr/include/freetype2 /opt/sp16/sysroot/usr/include/ft2build.h \
           /opt/sp16/sysroot/usr/lib/arm-linux-gnueabi/libfreetype.so /opt/sp16/sysroot/usr/lib/arm-linux-gnueabi/libfreetype.la \
           /opt/sp16/sysroot/usr/lib/arm-linux-gnueabi/libfreetype.a \
 && make install DESTDIR=/opt/sp16/sysroot \
 && cd / && rm -rf /tmp/freetype-*
# No global PKG_CONFIG_* here on purpose: they would also apply to JUCE's native juceaide build (see sp16-pkg-config).
ENV PATH_ORIG=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
    PATH=/opt/sp16/toolchain/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
WORKDIR /work

# JUCE 9's OpenGL ES backend on Linux includes <EGL/egl.h> and <EGL/eglext.h> (EGL 1.5 declarations). Copy the Khronos
# headers (arch-independent) into the sysroot. Headers only: the app never links libEGL/libGLESv2, it resolves the
# Vivante driver flavour at run time (hw/platform/common/display/gldispatch), and sp16-pkg-config cannot see these
# native packages, so JUCE's optional pkg-config lookup for egl/gl/glesv2 finds nothing to link.
# JUCE 9's juce_gui_basics also includes XInput2.h and Xcomposite.h, which the wheezy sysroot lacks; JUCE loads libXi
# and libXcomposite with dlopen at run time (X11Symbols), so only their declarations are needed (newer XI2.h replaces
# wheezy's so XInput2.h compiles).
RUN apt-get update && apt-get install -y --no-install-recommends libegl-dev libgles-dev libxi-dev libxcomposite-dev \
 && cp -r /usr/include/EGL /usr/include/GLES2 /usr/include/KHR /opt/sp16/sysroot/usr/include/ \
 && cp /usr/include/X11/extensions/XInput2.h /usr/include/X11/extensions/XI2.h /usr/include/X11/extensions/Xcomposite.h \
       /usr/include/X11/extensions/composite.h /opt/sp16/sysroot/usr/include/X11/extensions/ \
 && rm -rf /var/lib/apt/lists/*

# qemu-arm (user mode) runs unit tests built for the device on any development machine (NEON ↔ scalar parity, not
# timing). A build tool only; never shipped.
RUN apt-get update && apt-get install -y --no-install-recommends qemu-user && rm -rf /var/lib/apt/lists/*
