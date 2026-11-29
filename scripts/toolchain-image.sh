# shellcheck shell=sh
# Sourced by the build scripts (POSIX sh, from the repository root): the toolchain image.
#   toolchain_hash             SHA-256 over what the image is built from: toolchain/Dockerfile and the files its COPY
#                              lines take from the build context (not preview.Dockerfile, not stray files)
#   ensure_toolchain_image I   builds image I when it is missing (labelled with that hash, about 30 minutes); when it
#                              exists but was built from another toolchain/ (or before the label), only warns: a
#                              rebuild is never started on its own.
#   ensure_preview_image B I   builds image I (toolchain/preview.Dockerfile, a minute) from base image B when it is
#                              missing or was built from another B image (labelled with B's image ID), e.g. after B was
#                              rebuilt.

sha256() { if command -v sha256sum >/dev/null 2>&1; then sha256sum; else shasum -a 256; fi | cut -d' ' -f1; }

toolchain_hash()
{
    { echo toolchain/Dockerfile
      awk '$1 == "COPY" && $2 !~ /^--/ { for (i = 2; i < NF; i++) print "toolchain/" $i }' toolchain/Dockerfile
    } | LC_ALL=C sort | while IFS= read -r f; do
        printf '%s %s\n' "$f" "$(sha256 < "$f")"
    done | sha256
}

ensure_toolchain_image()
{
    want=$(toolchain_hash)
    if ! docker image inspect "$1" >/dev/null 2>&1; then
        docker build --label sp16.toolchain.hash="$want" -t "$1" toolchain
        return
    fi
    have=$(docker image inspect --format '{{ index .Config.Labels "sp16.toolchain.hash" }}' "$1" 2>/dev/null || true)
    if [ "$have" != "$want" ]; then
        echo "warning: $1 was not built from the current toolchain/ (or before images were labelled); to rebuild it" >&2
        echo "  (about 30 minutes): docker build --label sp16.toolchain.hash=$want -t $1 toolchain" >&2
    fi
}

ensure_preview_image()
{
    base_id=$(docker image inspect --format '{{.Id}}' "$1")
    have=$(docker image inspect --format '{{ index .Config.Labels "sp16.preview.base" }}' "$2" 2>/dev/null || true)
    if [ "$have" != "$base_id" ]; then
        docker build --label sp16.preview.base="$base_id" -t "$2" --build-arg BASE="$1" -f toolchain/preview.Dockerfile toolchain
    fi
}
