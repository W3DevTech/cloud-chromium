FROM mcr.microsoft.com/devcontainers/typescript-node:1-22-bookworm

SHELL ["/bin/bash", "-o", "pipefail", "-c"]

ENV DEBIAN_FRONTEND=noninteractive

# Copy Chromium dependency installer so system dependencies can be baked into
# the devcontainer image instead of installed at runtime in post-create.
COPY deps/chromium/build /tmp/chromium-build

RUN apt-get update \
  && apt-get install -y --no-install-recommends sudo ca-certificates curl \
  && /tmp/chromium-build/install-build-deps.sh --no-prompt --unsupported \
  && rm -rf /tmp/chromium-build \
  && rm -rf /var/lib/apt/lists/*

ARG BUN_VERSION=1.4.2
ENV BUN_INSTALL=/home/node/.bun
ENV PATH=${BUN_INSTALL}/bin:${PATH}

# Install the pinned Bun version for the default devcontainer user.
RUN su node -c "curl -fsSL https://bun.sh/install | bash -s -- bun-v${BUN_VERSION}"
