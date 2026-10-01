FROM mcr.microsoft.com/devcontainers/typescript-node:1-22-bookworm@sha256:7c2e711a4f7b02f32d2da16192d5e05aa7c95279be4ce889cff5df316f251c1d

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
ARG DEPOT_TOOLS_REVISION=9656a8db85ab195c2f169cd53f29b7fbccb969b8
ENV BUN_INSTALL=/home/node/.bun
ENV PATH=${BUN_INSTALL}/bin:/opt/depot_tools:${PATH}
ENV DEPOT_TOOLS_UPDATE=0

RUN git clone --depth 1 https://chromium.googlesource.com/chromium/tools/depot_tools.git /opt/depot_tools \
  && git -C /opt/depot_tools fetch --depth 1 origin ${DEPOT_TOOLS_REVISION} \
  && git -C /opt/depot_tools checkout --detach ${DEPOT_TOOLS_REVISION} \
  && chown -R node:node /opt/depot_tools \
  && su node -c "/opt/depot_tools/ensure_bootstrap && /opt/depot_tools/gclient help >/dev/null"

# Install the pinned Bun version for the default devcontainer user.
RUN su node -c "curl -fsSL https://bun.sh/install | bash -s -- bun-v${BUN_VERSION}"
