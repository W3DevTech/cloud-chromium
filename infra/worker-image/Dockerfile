FROM oven/bun:1.4.2-debian@sha256:4f6e31d1a54d6a3dd312daef655fc998101b5043d52e12592ac293ef04b9bc73

USER root
RUN apt-get update \
  && apt-get install -y --no-install-recommends \
    ca-certificates ffmpeg fonts-liberation libasound2t64 libatk-bridge2.0-0t64 \
    libatk1.0-0t64 libcups2t64 libdbus-1-3 libdrm2 libgbm1 libglib2.0-0t64 \
    libgtk-3-0t64 libnspr4 libnss3 libpango-1.0-0 libx11-6 libxcb1 libxtst6 \
    libxcomposite1 libxdamage1 libxext6 libxfixes3 libxkbcommon0 libxrandr2 util-linux \
  && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY SKILL.md ./
COPY package.json bun.lock ./
COPY packages/auth/package.json packages/auth/
COPY packages/contracts/package.json packages/contracts/
COPY packages/identity/package.json packages/identity/
COPY packages/sdk/package.json packages/sdk/
COPY services/control-plane/package.json services/control-plane/
COPY services/worker/package.json services/worker/
RUN bun install --production --frozen-lockfile

COPY packages/auth/src/ packages/auth/src/
COPY packages/auth/drizzle/ packages/auth/drizzle/
COPY packages/contracts/src/ packages/contracts/src/
COPY packages/identity/src/ packages/identity/src/
COPY services/control-plane/src/ services/control-plane/src/
COPY infra/worker-image/entry.ts infra/worker-image/
COPY --from=browser / /opt/browser/

RUN mkdir -p /var/lib/cloud-chromium/profiles \
  && chown -R bun:bun /var/lib/cloud-chromium \
  && chmod 0700 /var/lib/cloud-chromium /var/lib/cloud-chromium/profiles \
  && cd /opt/browser \
  && sha256sum --strict --quiet --check SHA256SUMS \
  && test -x CloudChromium \
  && ./CloudChromium --version

ENV CLOUD_CHROME_RUNTIME=chromium \
  CLOUD_CHROME_CONTROL_PORT=8080 \
  CLOUD_CHROME_CHROME_BINARY=/opt/browser/CloudChromium \
  CLOUD_CHROME_STATE_PATH=/var/lib/cloud-chromium/control-plane.json \
  CLOUD_CHROME_USER_DATA_ROOT=/var/lib/cloud-chromium/profiles \
  CLOUD_CHROME_WORKER_LOCATION=cloud
USER bun
EXPOSE 8080
ENTRYPOINT ["bun", "/app/infra/worker-image/entry.ts"]
