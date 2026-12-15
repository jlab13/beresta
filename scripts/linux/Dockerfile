# the Linux build and test environment of scripts/linux-test.sh
FROM ubuntu:24.04
# set only when the image is built through the host's proxy (BRS_HOST_PROXY=1)
ARG http_proxy
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        build-essential clang cmake ninja-build pkg-config git ca-certificates \
        libsodium-dev libzstd-dev libcurl4-openssl-dev \
    && rm -rf /var/lib/apt/lists/*
