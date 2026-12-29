#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
VERIFY_APP="$ROOT_DIR/Scripts/verify-app.sh"
VERIFY_PKG="$ROOT_DIR/Scripts/verify-pkg.sh"
BUILD_PKG="$ROOT_DIR/Scripts/build-pkg.sh"
PACKAGE_RELEASE="$ROOT_DIR/Scripts/package-release.sh"
PACKAGE_ALL="$ROOT_DIR/Scripts/package-all.sh"
EXPORT_OSS="$ROOT_DIR/Scripts/export-open-source.sh"
EXPORT_MANIFEST="$ROOT_DIR/Scripts/open-source-exclude.txt"

assert_contains() {
  local file="$1" needle="$2"
  grep -Fq -- "$needle" "$file" || {
    echo "release contract missing '$needle' in $file" >&2
    exit 1
  }
}

assert_not_contains() {
  local file="$1" needle="$2"
  if grep -Fq -- "$needle" "$file"; then
    echo "release contract must not contain '$needle' in $file" >&2
    exit 1
  fi
}

for file in "$VERIFY_APP" "$VERIFY_PKG" "$BUILD_PKG" "$PACKAGE_RELEASE" "$PACKAGE_ALL" "$EXPORT_OSS"; do
  test -x "$file"
done
test -f "$EXPORT_MANIFEST"
# Exactly one packager: the old standalone open-source packager is gone.
for script in "$ROOT_DIR"/Scripts/package-*.sh; do
  if [[ "$script" != "$PACKAGE_RELEASE" && "$script" != "$PACKAGE_ALL" ]]; then
    echo "unexpected packager present: $script" >&2
    exit 1
  fi
done
for file in "$VERIFY_APP" "$VERIFY_PKG" "$BUILD_PKG"; do
  assert_contains "$file" 'com.paretocybernetics.ultravox'
done
assert_contains "$ROOT_DIR/apps/desktop/macos/Info.plist" 'UltraVox uses Screen &amp; System Audio Recording'
assert_contains "$ROOT_DIR/apps/desktop/macos/Info.plist" '<string>UltraVox</string>'
assert_contains "$ROOT_DIR/apps/desktop/macos/Info.plist" 'CFBundleDisplayName'
assert_not_contains "$ROOT_DIR/apps/desktop/macos/Info.plist" 'UltraTerm'
assert_contains "$ROOT_DIR/clack/app/src/commands.clack" 'Screen Recording access is disabled for UltraVox'
assert_not_contains "$ROOT_DIR/clack/app/src/commands.clack" 'Screen Recording access is disabled for UltraTerm'
assert_contains "$ROOT_DIR/clack/app/src/commands.clack" 'Privacy_ScreenCapture'
assert_contains "$PACKAGE_RELEASE" 'verify-app.sh'
for file in "$VERIFY_APP" "$VERIFY_PKG"; do
  assert_contains "$file" 'T63VT9UAY2'
done
assert_contains "$PACKAGE_RELEASE" 'REQUIRE_SIGNED="$SIGNED_RELEASE"'
assert_contains "$BUILD_PKG" 'verify-app.sh'
assert_contains "$VERIFY_APP" 'codesign --verify --deep --strict'
assert_contains "$VERIFY_APP" 'Designated requirement does not bind'
assert_contains "$VERIFY_PKG" 'install=/Applications'
assert_contains "$VERIFY_PKG" 'Per-user installation is disabled'
assert_contains "$VERIFY_PKG" 'PackageInfo'
assert_contains "$VERIFY_PKG" 'xcrun stapler validate'
assert_contains "$BUILD_PKG" '--install-location /Applications'
assert_contains "$BUILD_PKG" '--component-plist "$COMPONENT_PLIST"'
assert_contains "$BUILD_PKG" '--root "$PAYLOAD_ROOT"'
assert_contains "$BUILD_PKG" 'ditto "$APP_PATH" "$PAYLOAD_ROOT/UltraVox.app"'
assert_not_contains "$BUILD_PKG" '--component "$APP_PATH"'
assert_contains "$BUILD_PKG" '<key>BundleIsRelocatable</key><false/>'
assert_contains "$VERIFY_PKG" 'count(/pkg-info/relocate/bundle)'
assert_contains "$BUILD_PKG" 'Refusing to produce an unsigned production package'
assert_not_contains "$BUILD_PKG" '--requirements'
assert_contains "$BUILD_PKG" 'unset APPLE_SIGNING_IDENTITY APPLE_INSTALLER_SIGNING_IDENTITY'
assert_contains "$PACKAGE_RELEASE" 'APPLE_SIGNING_IDENTITY:?APPLE_SIGNING_IDENTITY is required'
assert_contains "$PACKAGE_RELEASE" 'APPLE_INSTALLER_SIGNING_IDENTITY:?APPLE_INSTALLER_SIGNING_IDENTITY is required'
assert_contains "$PACKAGE_RELEASE" 'NOTARYTOOL_PROFILE:?NOTARYTOOL_PROFILE is required'
assert_not_contains "$PACKAGE_RELEASE" '/Users/'
assert_contains "$PACKAGE_RELEASE" 'ARCHIVE_NAME="${PAYLOAD_NAME}.zip"'
assert_contains "$PACKAGE_RELEASE" 'verify-app.sh'
assert_contains "$ROOT_DIR/.gitmodules" 'third_party/mediaremote-adapter'
# The retired music helper remains archival source only, never a build or bundle input.
assert_not_contains "$PACKAGE_RELEASE" 'MediaRemoteAdapter'
assert_not_contains "$PACKAGE_RELEASE" 'mediaremote-adapter'
assert_not_contains "$PACKAGE_RELEASE" 'ADAPTER_'
assert_not_contains "$PACKAGE_RELEASE" 'cmake'
assert_contains "$VERIFY_APP" 'Retired music helper must not be bundled'
assert_not_contains "$VERIFY_APP" 'APP_ADAPTER_FRAMEWORK'

# One product, one asset family: UltraVox-<platform> with compatibility copies.
assert_contains "$PACKAGE_RELEASE" 'PAYLOAD_NAME="UltraVox-${PLATFORM}"'
assert_contains "$PACKAGE_RELEASE" 'STABLE_PKG="${OUTPUT_DIR}/UltraVox-${PLATFORM}.pkg"'
assert_contains "$PACKAGE_RELEASE" 'for family in UltraVox-Light UltraVox-Pro; do'
assert_contains "$PACKAGE_RELEASE" 'clack/app/src/pro'
assert_not_contains "$PACKAGE_RELEASE" 'UltraVox-Pro-macos'
assert_not_contains "$PACKAGE_RELEASE" 'UltraVox-Light-macos'
assert_contains "$BUILD_PKG" 'PKG_PRODUCT="UltraVox"'
assert_not_contains "$BUILD_PKG" 'UltraVox-Pro'
assert_contains "$BUILD_PKG" 'UltraVox Light.app'
assert_contains "$BUILD_PKG" 'UltraVox Pro.app'
assert_contains "$ROOT_DIR/clack/app/src/legacy_migration.clack" 'const IDENTIFIER_PREFIX: &str = "com.paretocybernetics.";'
assert_not_contains "$ROOT_DIR/README.md" '/releases/latest'
# Download links name the exact release tag, never legacy latest.
assert_contains "$ROOT_DIR/README.md" '/releases/tag/v0.15.12'
# README Privacy is a short summary (<= 6 non-empty lines) linking PRIVACY.md,
# which carries the detail; docs/updates.md no longer claims a long README section.
privacy_lines="$(awk '/^## Privacy$/{f=1;next} /^## /{f=0} f && NF' "$ROOT_DIR/README.md" | wc -l | tr -d ' ')"
[[ "$privacy_lines" -ge 1 && "$privacy_lines" -le 6 ]] || {
  echo "README Privacy must be 1-6 non-empty lines (has $privacy_lines)" >&2; exit 1;
}
awk '/^## Privacy$/{f=1;next} /^## /{f=0} f' "$ROOT_DIR/README.md" | grep -Fq '(PRIVACY.md)' || {
  echo 'README Privacy must link PRIVACY.md' >&2; exit 1;
}
for detail in 'ultravox-update-check' 'ULTRAVOX_NO_UPDATE_CHECK=1' 'software.paretocybernetics.com' \
  'update-check.json' 'update-preferences.json' 'recordings.sqlite' '--no-cache-dir' 'Delete all' 'retex vocabulary'; do
  assert_contains "$ROOT_DIR/PRIVACY.md" "$detail"
done
assert_not_contains "$ROOT_DIR/docs/updates.md" 'Disclosure scope'
# Expired-leftover sweep (PRIVACY.md lifetime table) runs a minute after launch.
assert_contains "$ROOT_DIR/clack/app/src/lib.clack" 'retention::spawn_settled_cleanup'
assert_contains "$ROOT_DIR/PRIVACY.md" 'how long it lasts'
assert_not_contains "$ROOT_DIR/docs/updates.md" 'intentionally keeps a longer'
# Update contract v1 (docs/updates.md): daily anonymous opt-out check, opt-in install.
assert_contains "$ROOT_DIR/docs/updates.md" '<!-- update-contract: v1 -->'
assert_contains "$ROOT_DIR/README.md" '(docs/updates.md)'
assert_contains "$ROOT_DIR/CHANGELOG.md" '## 0.15.12'
assert_contains "$ROOT_DIR/clack/app/src/update.clack" 'const CHECK_INTERVAL_SECS: u64 = 24 * 60 * 60;'
assert_contains "$ROOT_DIR/clack/app/src/update.clack" 'const CHECK_TIMEOUT: Duration = Duration::from_secs(4);'
assert_contains "$ROOT_DIR/clack/app/src/update.clack" 'const CHECK_USER_AGENT: &str = "ultravox-update-check";'
assert_contains "$ROOT_DIR/clack/app/src/update.clack" 'pub const NO_UPDATE_CHECK_ENV: &str = "ULTRAVOX_NO_UPDATE_CHECK";'
assert_contains "$ROOT_DIR/clack/app/src/update.clack" 'fn checks_default_on_and_auto_install_defaults_off()'
assert_contains "$ROOT_DIR/clack/app/src/commands.clack" 'update::gated_check('
assert_contains "$ROOT_DIR/apps/desktop/src/pages/SettingsPage.tsx" 'Check for updates automatically'
assert_contains "$ROOT_DIR/apps/desktop/src/pages/SettingsPage.tsx" 'Install updates automatically'
assert_contains "$ROOT_DIR/apps/desktop/src/pages/SettingsPage.tsx" 'Check Now'
# Update notice (contract §2) and the registered notice/skip commands.
assert_contains "$ROOT_DIR/apps/desktop/src/components/UpdateNotice.tsx" 'Remind Me Later'
assert_contains "$ROOT_DIR/apps/desktop/src/components/UpdateNotice.tsx" 'Skip This Version'
assert_contains "$ROOT_DIR/apps/desktop/src/components/UpdateNotice.tsx" 'Automatically download and install updates in the future'
for command in get_update_preferences set_update_preferences check_for_update get_update_check_status \
  claim_update_notice skip_update_version install_update; do
  grep -Eq "^ *\"${command}\" => " "$ROOT_DIR/clack/app/src/dispatch.clack" || {
    echo "update command not registered: $command" >&2; exit 1;
  }
done
# There is no Rust and no Tauri in UltraVox: no source, no build files, no packages of the page. verify-app.sh looks into the app.
tracked="$(git -C "$ROOT_DIR" ls-files 2>/dev/null || true)"
[[ -n "$tracked" ]] || tracked="$(cd "$ROOT_DIR" && find . \( -name node_modules -o -name .build \) -prune -o -type f -print)"
if grep -E '\.rs$|(^|/)([Cc]argo\.(toml|lock)|\.cargo/.*|rust-toolchain(\.toml)?|rustfmt\.toml|clippy\.toml|build\.rs|tauri\.[a-z.]*conf\.json5?|Tauri\.toml|src-tauri/.*)$' <<<"$tracked"; then
  echo "release contract: Rust or Tauri files are back" >&2
  exit 1
fi
for file in package.json apps/desktop/package.json pnpm-lock.yaml apps/desktop/index.html; do
  if grep -Eiq '@tauri-apps/|__TAURI' "$ROOT_DIR/$file"; then
    echo "release contract: Tauri is back in $file" >&2
    exit 1
  fi
done
if grep -REl '@tauri-apps/|__TAURI' "$ROOT_DIR/apps/desktop/src"; then
  echo "release contract: Tauri is back in the page" >&2
  exit 1
fi
assert_contains "$VERIFY_APP" 'Rust or Tauri is in the app'
assert_not_contains "$ROOT_DIR/.gitmodules" 'autocorrect'
# The public export must carry the privacy and update-contract work.
for carried in docs/updates.md PRIVACY.md CHANGELOG.md clack/core/src/private_fs.clack; do
  if grep -Fxq -- "$carried" "$EXPORT_MANIFEST"; then
    echo "release contract: $carried must not be excluded from the open-source export" >&2
    exit 1
  fi
done
assert_contains "$EXPORT_OSS" 'update-contract: v1'
assert_contains "$ROOT_DIR/clack/app/src/update.clack" '/releases?per_page=100'
assert_contains "$ROOT_DIR/clack/app/src/update.clack" '/releases/download/{tag}'
assert_not_contains "$ROOT_DIR/clack/app/src/update.clack" '/releases/latest/download'
assert_not_contains "$ROOT_DIR/clack/app/src/update.clack" 'format!("{feed}/releases/latest")'
assert_contains "$PACKAGE_ALL" 'Scripts/package-release.sh'
assert_contains "$PACKAGE_ALL" 'clack/tools/package.py'
assert_not_contains "$PACKAGE_ALL" 'ultravox-''light'
assert_contains "$EXPORT_OSS" 'open-source-exclude.txt'
assert_contains "$ROOT_DIR/clack/app/src/update.clack" '.UltraVox.previous'
assert_contains "$ROOT_DIR/clack/app/src/update.clack" 'Update designated requirement does not match UltraVox'
assert_contains "$ROOT_DIR/clack/app/src/update.clack" "verify the update's notarization"

# The public metadata must retain one product identity and release version.
node - <<'NODE' "$ROOT_DIR"
const fs = require('node:fs');
const path = require('node:path');
const root = process.argv[2];
const packageJson = JSON.parse(fs.readFileSync(path.join(root, 'package.json'), 'utf8'));
const desktopJson = JSON.parse(fs.readFileSync(path.join(root, 'apps/desktop/package.json'), 'utf8'));
const bezel = fs.readFileSync(path.join(root, 'clack/app/bezel.toml'), 'utf8');
if (packageJson.scripts['release:publish']) throw new Error('private publisher exposed');
if (!packageJson.scripts['test:all'].startsWith('pnpm --filter ultravox-desktop build && pnpm app:test')) throw new Error('the page must build before the backend tests');
const version = packageJson.version;
if (!/^\d+\.\d+\.\d+$/.test(version)) throw new Error(`invalid release version ${version}`);
if (desktopJson.version !== version) throw new Error(`version drift: apps/desktop/package.json=${desktopJson.version}`);
for (const file of ['clack/app/bezel.toml', 'clack/app/clack.toml', 'clack/control/clack.toml', 'clack/core/clack.toml', 'clack/bridge/clack.toml']) {
  const v = fs.readFileSync(path.join(root, file), 'utf8').match(/^version = "([^"]+)"$/m)?.[1];
  if (v !== version) throw new Error(`version drift: ${file}=${v}`);
}
if (!/^name = "UltraVox"$/m.test(bezel) || !/^identifier = "com\.paretocybernetics\.ultravox"$/m.test(bezel)) throw new Error('app identity drift');
if (!/^copyright = ".*Pareto Cybernetics"$/m.test(bezel)) throw new Error('public product branding must use Pareto Cybernetics');
if (!packageJson.scripts['app:dev'].includes('--identifier com.paretocybernetics.ultravox.dev')) {
  throw new Error('development builds must use an identity of their own, apart from production permissions');
}
NODE

echo 'release contract passed'
