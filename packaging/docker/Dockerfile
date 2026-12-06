# Manuscript compiler image: the release archive for the image's architecture on a slim base.
#
#   docker build -f packaging/docker/Dockerfile --build-arg VERSION=2026.12.0 -t manuscript .
#   docker run --rm -v "$PWD":/work -w /work manuscript <command> ...
#
# The compiler ships its own linker and runtime and needs only libc, so no toolchain is installed.
FROM debian:bookworm-slim AS fetch
ARG VERSION
ARG TARGETARCH
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /dl
RUN test -n "$VERSION" || { echo "pass --build-arg VERSION=<release>" >&2; exit 1; }; \
    name="manuscript-$VERSION-linux-$TARGETARCH"; \
    base="https://github.com/manuscript-lang/manuscript/releases/download/$VERSION"; \
    curl -fsSL -o "$name.tar.gz" "$base/$name.tar.gz" \
    && curl -fsSL -o "$name.tar.gz.sha256" "$base/$name.tar.gz.sha256" \
    && echo "$(cut -d ' ' -f 1 "$name.tar.gz.sha256")  $name.tar.gz" | sha256sum -c - \
    && tar -xzf "$name.tar.gz" && mv "$name" /out

FROM debian:bookworm-slim
# git: package installs fetch pinned commits. ca-certificates: https.
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates git \
    && rm -rf /var/lib/apt/lists/*
COPY --from=fetch /out/bin/ /usr/local/bin/
COPY --from=fetch /out/lib/ /usr/local/lib/
COPY --from=fetch /out/LICENSE /usr/local/share/doc/manuscript/LICENSE
WORKDIR /work
ENTRYPOINT ["ms"]
