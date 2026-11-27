#!/usr/bin/env bash
# Regenerate patches/rexglue-sdk/trials-hd.patch from the working tree of the
# thirdparty/rexglue-sdk submodule (all local changes vs. the pinned commit).
# CMake applies this patch to a clean SDK checkout at configure time.
#
# The description at the top of the patch (everything before the first
# "diff --git") is kept as it is: edit it in the patch file when adding a
# change. Only the diff below it is regenerated.
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
sdk="$root/thirdparty/rexglue-sdk"
revision="$(git -C "$sdk" rev-parse HEAD)"
case "$revision" in
  c94f5ebdcb3c9d1a460ca48e04f9758448f8d518) out="$root/patches/rexglue-sdk/trials-hd.patch" ;;
  ebac1cf0d04bab0042a5dd6148b34ab3953e9c0d) out="$root/patches/rexglue-sdk/trials-hd-v011.patch" ;;
  *) echo "No Trials SDK patch is configured for revision $revision" >&2; exit 1 ;;
esac

# Include new files in the diff without staging their contents.
git -C "$sdk" ls-files --others --exclude-standard -z | xargs -0 -r git -C "$sdk" add -N --

header="$(mktemp)"
trap 'rm -f "$header"' EXIT
if [[ -f "$out" ]]; then
  sed '/^diff --git /,$d' "$out" >"$header"
fi
{
  cat "$header"
  git -C "$sdk" diff
} >"$out.new"
mv "$out.new" "$out"
echo "wrote $out ($(grep -c '^diff --git' "$out") files)"
