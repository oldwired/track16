#!/bin/sh
# Builds and runs the host tests (tests/) inside the toolchain container, natively for the build machine: the player
# engine's (player_test) and the hardware layer's device-independent parts (hw_test). Uses the preview image (the
# toolchain image plus the build machine's ALSA headers, toolchain/preview.Dockerfile) for hw_test's audio_map test.
# Module files: the folder given as $1 (default: ../modules next to this repository); --no-modules runs only the
# tests that need none.
#   scripts/test-host.sh [modules-folder | --no-modules]
set -eu
cd "$(dirname "$0")/.."
base=${TOOLCHAIN_IMAGE:-sp16-toolchain:gcc11-egl}
image=sp16-toolchain:preview
. scripts/toolchain-image.sh
ensure_toolchain_image "$base"
ensure_preview_image "$base" "$image"
if [ "${1:-}" = --no-modules ]; then
  modules=$(mktemp -d) # an empty folder
  trap 'rmdir "$modules"' EXIT
  player_args="/modules --no-modules"
else
  modules=$(cd "${1:-../modules}" && pwd)
  player_args=/modules
fi
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$PWD":/work -v "$modules":/modules:ro -w /work "$image" sh -c "
  set -e
  [ -f build/host-tests/build.ninja ] || cmake -S tests -B build/host-tests -G Ninja
  cmake --build build/host-tests -j\$(nproc)
  build/host-tests/hw_test
  build/host-tests/player_test $player_args
"
