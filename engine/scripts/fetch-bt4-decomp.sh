#!/usr/bin/env bash
# Fetch the BT4 decompilation (AGPL-3.0, separate project) as an independent checkout at a pinned commit.
# It is NOT vendored into WiiU-PORT-LAB. See docs/bt4-decomp-strategy.md.
#   WPL_REFS   parent directory for reference checkouts (default: <repo>/../refs)
set -euo pipefail
REPO_URL="https://github.com/NauTaro/DBZ-BT4-Tag-Team-Decomp.git"
PIN="61bd7b3"   # 2026-11-28 "Make replay headers available in release builds"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REFS="${WPL_REFS:-$ROOT/../refs}"
DEST="$REFS/DBZ-BT4-Tag-Team-Decomp"

mkdir -p "$REFS"
if [ ! -d "$DEST/.git" ]; then
    git clone --filter=blob:none "$REPO_URL" "$DEST"
fi
cd "$DEST"
if ! git cat-file -e "$PIN^{commit}" 2>/dev/null; then
    git fetch --unshallow 2>/dev/null || git fetch origin
fi
git -c advice.detachedHead=false checkout "$PIN"
echo "BT4 decomp at $DEST ($(git rev-parse --short HEAD))"
