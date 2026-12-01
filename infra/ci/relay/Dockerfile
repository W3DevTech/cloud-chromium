FROM debian:trixie-slim
RUN apt-get update -qq && apt-get install -y --no-install-recommends wireguard-tools iproute2 iptables && rm -rf /var/lib/apt/lists/*
COPY forward.sh /usr/local/bin/forward
ENTRYPOINT ["/bin/sh", "/usr/local/bin/forward"]
