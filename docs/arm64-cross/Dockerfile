# syntax=docker/dockerfile:1
FROM --platform=linux/arm64 rexglue-arm64-base:latest AS sysroot

FROM --platform=linux/amd64 ubuntu:26.04
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      clang-21 lld-21 cmake ninja-build pkg-config ca-certificates file binutils python3 \
    && rm -rf /var/lib/apt/lists/*
COPY --from=sysroot / /sysroot/
