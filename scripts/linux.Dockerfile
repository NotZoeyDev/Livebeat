# Where Livebeat for Linux is built; see scripts/linux.sh. What is built here runs on every system with a C library at
# least as new as this one's.
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates clang-20 cmake curl desktop-file-utils file git lld-20 make meson nasm ninja-build patchelf pkg-config squashfs-tools unzip \
    libasound2-dev libdbus-1-dev libdecor-0-dev libegl-dev libfontconfig-dev libfreetype-dev libharfbuzz-dev libpipewire-0.3-dev \
    libvulkan-dev libwayland-dev libx11-dev libxcb-randr0-dev libxcb1-dev libxcursor-dev libxext-dev libxfixes-dev libxi-dev \
    libxkbcommon-dev libxrandr-dev libxss-dev libxtst-dev wayland-protocols zlib1g-dev \
  && ln -s /usr/bin/clang-20 /usr/local/bin/clang && ln -s /usr/bin/clang++-20 /usr/local/bin/clang++ && ln -s /usr/bin/ld.lld-20 /usr/local/bin/ld.lld \
  && rm -rf /var/lib/apt/lists/*
# The version workspace.blood asks for.
ARG BLOOD_VERSION=0.0.25 BLOOD_SHA256=0c5e90877eda2a174500dbe02f37b35b0c5e771a7e60919b3eb42cb517fd7e84
RUN curl -fsSL -o /tmp/blood.tar.gz https://github.com/anomalyco/blood/releases/download/v$BLOOD_VERSION/blood-$BLOOD_VERSION-linux-x86_64.tar.gz \
  && echo "$BLOOD_SHA256  /tmp/blood.tar.gz" | sha256sum -c - && mkdir -p /opt/blood && tar -xzf /tmp/blood.tar.gz -C /opt/blood && rm /tmp/blood.tar.gz && chmod -R a+rX /opt/blood
# Blood lets its `ui` package read headers of the system only, so that is where wgpu-native's have to be.
COPY vendor.sh /tmp/vendor.sh
RUN eval "$(grep -E '^WGPU_[A-Z0-9]+=' /tmp/vendor.sh)" \
  && curl -fsSL -o /tmp/wgpu.zip https://github.com/gfx-rs/wgpu-native/releases/download/$WGPU_VERSION/wgpu-linux-x86_64-release.zip \
  && echo "$WGPU_SHA256  /tmp/wgpu.zip" | sha256sum -c - && mkdir -p /tmp/wgpu /usr/local/include/webgpu && unzip -q /tmp/wgpu.zip -d /tmp/wgpu \
  && find /tmp/wgpu/include -name '*.h' -exec cp {} /usr/local/include/webgpu/ \; && chmod -R a+rX /usr/local/include && rm -rf /tmp/wgpu /tmp/wgpu.zip /tmp/vendor.sh
ENV PATH=/opt/blood:/usr/local/bin:/usr/bin:/bin BLOOD=/opt/blood/blood
