# The build environment: clang + the PS5 payload SDK v0.50 + what FruitBasket's layout tools need. build.ps1 uses it.
FROM ubuntu:24.04
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        clang lld llvm make nasm ca-certificates wget unzip git python3 python3-numpy python3-pil \
    && rm -rf /var/lib/apt/lists/*
RUN wget -q https://github.com/ps5-payload-dev/sdk/releases/download/v0.50/ps5-payload-sdk.zip -O /tmp/sdk.zip \
    && unzip -q /tmp/sdk.zip -d /opt && rm /tmp/sdk.zip && ls /opt/ps5-payload-sdk/bin >/dev/null
# the sanitizer runtimes the PC tests are built with (make test)
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends libclang-rt-18-dev \
    && rm -rf /var/lib/apt/lists/*
ENV PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
WORKDIR /src
