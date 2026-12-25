#!/usr/bin/env bash
# Packages the official UltraVox build for the Mac (Scripts/package-release.sh),
# then for Linux and Windows (clack/tools/package.py). Run it on macOS arm64; it
# stages the UltraVox-<platform> assets plus the compatibility copies in release/.
# Operator prerequisites (per fleet release contract):
#   APPLE_SIGNING_IDENTITY + APPLE_INSTALLER_SIGNING_IDENTITY set, or the
#   shared notarization keychain profile available for `xcrun notarytool`.
set -euo pipefail

export PATH="/opt/homebrew/bin:/usr/local/bin:${PATH}"

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${ROOT_DIR}"

printf '==> Packaging UltraVox on %s/%s\n' "$(uname -s)" "$(uname -m)"
./Scripts/package-release.sh
python3 -I clack/tools/package.py

printf '\nAssets ready for upload:\n'
for asset in release/*; do if [[ -f "$asset" ]]; then printf '%s\n' "$asset"; fi; done

cat <<'NOTE'

Next steps (operator runbook — do not commit tokens):
  Publish the public release to the canonical repository:
    ./Scripts/publish-release.sh
NOTE
