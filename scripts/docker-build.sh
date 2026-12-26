#!/usr/bin/env bash
# Build one game's runtime-only title with nothing but Docker: for a Mac, or a
# PC without devkitPro. The title goes to build/games/. It holds no game data;
# copy the game and its shader pack with the desktop app or scripts/sdftp.py.
#
#   scripts/docker-build.sh [games/<folder>]    (default: games/splatoon-raiders)
#
# O2N_KEYS: your own console's keyset (default ~/.switch/prod.keys). It is
# mounted read-only and never copied. O2N_DOCKER_PLATFORM: linux/amd64 or
# linux/arm64 (default: this computer's own).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PROFILE="${1:-games/splatoon-raiders}"
KEYS="${O2N_KEYS:-$HOME/.switch/prod.keys}"
IMAGE=ounce2nx-build
PLATFORM=(${O2N_DOCKER_PLATFORM:+--platform "$O2N_DOCKER_PLATFORM"})

command -v docker >/dev/null || { echo "docker-build: Docker is required" >&2; exit 1; }
[ -f "$ROOT/$PROFILE/profile.ini" ] || { echo "docker-build: no profile in $PROFILE" >&2; exit 1; }
[ -f "$KEYS" ] || { echo "docker-build: no keyset at $KEYS (set O2N_KEYS)" >&2; exit 1; }

docker build ${PLATFORM[@]+"${PLATFORM[@]}"} -t "$IMAGE" - <<'EOF'
FROM devkitpro/devkita64:latest
RUN apt-get update && apt-get install -y --no-install-recommends \
    meson ninja-build bison flex python3-mako python3-venv && rm -rf /var/lib/apt/lists/*
EOF

docker run --rm ${PLATFORM[@]+"${PLATFORM[@]}"} -v "$ROOT":/src \
    -v "$KEYS":/root/.switch/prod.keys:ro -w /src "$IMAGE" bash -ec '
git config --global --add safe.directory "*"
scripts/build-hacbrewpack.sh
scripts/build-shader-tools.sh --uam-only
make -C app FRONT=game -j"$(nproc)"
python3 scripts/pack-game.py pack "$1" --runtime-only' _ "$PROFILE"
ls -l "$ROOT"/build/games/*.nsp
