# SPDX-License-Identifier: AGPL-3.0-or-later
# Construire depuis la racine du dépôt Station.
FROM debian:trixie-slim@sha256:faa19aad47c2bab02ff384beff2e98af8a452d6a089015a639b502e123d48979 AS base

FROM base AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
      gcc-14 libc6-dev make pkg-config python3 libevent-dev libjansson-dev libssl-dev zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
# Seules la charte et les ressources web de référence sont nécessaires, sans compilateur Rust.
COPY oracle/crates/charte/ oracle/crates/charte/
COPY oracle/crates/station-core/src/ui/ oracle/crates/station-core/src/ui/
COPY c_port/ c_port/
# Clé publique de publication, incluse dans le programme.
COPY deploy/station/cle-publication.pub deploy/station/
RUN make -s -C c_port -j"$(nproc)" CC=gcc-14 BUILD=build build/rtkc-station \
    && strip c_port/build/rtkc-station

FROM base AS station
RUN apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates tzdata libevent-core-2.1-7t64 libevent-extra-2.1-7t64 \
      libevent-openssl-2.1-7t64 libjansson4 libssl3t64 zlib1g \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --uid 10002 --home /nonexistent --shell /usr/sbin/nologin --groups dialout station \
    && install -d -o station -g station -m 0700 /etc/rtkc-station /var/lib/rtkc-station
COPY --chmod=0755 deploy/station/station-launcher.sh /usr/local/libexec/rtkc/station-launcher.sh
COPY --from=build /src/c_port/build/rtkc-station /usr/local/bin/rtkc-station
ENV STATION_CONFIG=/etc/rtkc-station/station.toml STATION_BASE_DIR=/var/lib/rtkc-station
EXPOSE 8080
USER station
ENTRYPOINT ["/usr/local/libexec/rtkc/station-launcher.sh"]
CMD ["/usr/local/bin/rtkc-station"]
