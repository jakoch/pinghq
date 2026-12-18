# syntax=docker/dockerfile:1

# ----------------------------------------------------------------------------
# build stage
# ----------------------------------------------------------------------------
# Pin the base images by digest in production; tags are kept readable here.
FROM debian:trixie AS builder

ARG TARGETARCH
ARG CMAKE_VERSION=4.4.5

ENV DEBIAN_FRONTEND=noninteractive

RUN echo "Packages" && \
    apt-get update && apt-get install --no-install-recommends --assume-yes \
      build-essential \
      ca-certificates \
      clang-22 \
      curl \
      git \
      lld-22 \
      ninja-build \
      pkg-config \
      tar \
      unzip \
      zip && \
    # Cleanup
    apt-get autoremove -y && \
    apt-get clean autoclean && \
    rm -rf /var/lib/apt/lists/* /tmp/* /var/tmp/*

# Debian trixie ships CMake 3.31, but the project requires >= 4.3.
RUN echo "Install CMake" && \
    case "${TARGETARCH}" in \
      amd64) cmake_arch=x86_64 ;; \
      arm64) cmake_arch=aarch64 ;; \
      *) echo "Unsupported architecture: ${TARGETARCH}" >&2; exit 1 ;; \
    esac && \
    curl -fsSL -o /tmp/cmake.tar.gz \
      "https://github.com/Kitware/CMake/releases/download/v${CMAKE_VERSION}/cmake-${CMAKE_VERSION}-linux-${cmake_arch}.tar.gz" && \
    mkdir -p /opt/cmake && \
    tar -xzf /tmp/cmake.tar.gz -C /opt/cmake --strip-components=1 && \
    ln -s /opt/cmake/bin/cmake /usr/local/bin/cmake && \
    rm -f /tmp/cmake.tar.gz && \
    cmake --version

WORKDIR /src

# vcpkg: dependency versions are pinned by vcpkg.json's builtin-baseline.
# The clone is shallow, so fetch the pinned baseline commit explicitly.
ENV VCPKG_ROOT=/opt/vcpkg
COPY vcpkg.json .
RUN echo "Setup VCPKG" && \
    git clone --depth 1 https://github.com/microsoft/vcpkg "$VCPKG_ROOT" && \
    git -C "$VCPKG_ROOT" fetch --depth 1 origin \
      "$(sed -n 's/.*"builtin-baseline": *"\([^"]*\)".*/\1/p' vcpkg.json)" && \
    git -C "$VCPKG_ROOT" checkout --detach FETCH_HEAD && \
    "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics

COPY . .

# The preset sets the vcpkg toolchain ($env{VCPKG_ROOT}) and the build folder
# (out/build/<preset>).
RUN cmake --preset clang22-x64-linux-rel && \
    cmake --build out/build/clang22-x64-linux-rel --target pinghq -j"$(nproc)"

# ----------------------------------------------------------------------------
# runtime stage
# ----------------------------------------------------------------------------
FROM debian:trixie-slim AS runtime

ENV DEBIAN_FRONTEND=noninteractive

# ca-certificates: outbound TLS trust (webhook, SMTP, OIDC);
# libstdc++6: C++ runtime.
RUN echo "Packages" && \
    apt-get update && apt-get install --no-install-recommends --assume-yes \
      ca-certificates \
      libstdc++6 && \
    # Cleanup
    apt-get autoremove -y && \
    apt-get clean autoclean && \
    rm -rf /var/lib/apt/lists/* /tmp/* /var/tmp/*

RUN echo "Create the user" && \
    groupadd --gid 10001 pinghq && \
    useradd --uid 10001 --gid pinghq --no-create-home --shell /usr/sbin/nologin pinghq && \
    mkdir -p /data && \
    chown pinghq:pinghq /data

COPY --from=builder /src/out/build/clang22-x64-linux-rel/pinghq /usr/local/bin/pinghq

USER 10001:10001
VOLUME ["/data"]
EXPOSE 8080
HEALTHCHECK --interval=30s --timeout=5s --start-period=10s --retries=3 \
    CMD ["/usr/local/bin/pinghq", "--healthcheck"]

ENTRYPOINT ["/usr/local/bin/pinghq"]

# CMD is used to provide default arguments for the entrypoint instruction.
# The pinghq CLI takes the config path as its only positional argument.
CMD ["/data/config.json"]
