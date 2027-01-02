# Desktop Release Packaging How-to Guide

This guide covers building, signing, verifying, and publishing macOS and Windows desktop packages and update metadata. For the unified release procedure, the Linux AppImage (`RawLabLinux/Packaging/build-ubuntu22-appimage.sh`, isolated Ubuntu 22.04 `glibc 2.35+` build + `collect_sources.py`), provenance, Draft-to-Publish, and local config conventions (`"$HOME/.config/rawlab/release-env.sh"` and `"$HOME/.config/rawlab/release-hosts.md"`), see [release-packaging-guide.md](release-packaging-guide.md). Running these scripts does not authorize a release, upload, tag, or replacement of a user's installed app.

---

## 1. How to Set Release Version and Shared AI / Analog Inputs

### Prerequisites

- Explicit release authorization from the repository owner.
- Python 3.12 and build tools for the target platform.

### Steps

1. Set the approved version and build number in `Shared/version.json`, then synchronize and verify platform manifests:

   ```bash
   python3 scripts/version/generate.py
   python3 scripts/version/generate.py --check
   ```

2. Verify shared asset boundaries (keep ordinary development builds on defaults):
   - **AI runtimes and catalog (v2)**: Apple Silicon macOS (`arm64`), Windows (`x64`), and Linux (`x86_64` AppImage) release packages bundle the inference runtimes (ONNX Runtime `1.23.2` on macOS; ONNX Runtime DirectML `1.23.0` / DirectML `1.15.4` on Windows, pinned in `scripts/ci/ai-inputs.py` and `RawLabWindows/build.ps1`; ONNX Runtime `1.28.3` + WebGPU plugin `0.2.1` on Linux, pinned in `RawLabLinux/Packaging/fetch-ai-runtime.sh` and packaged in an isolated Ubuntu 22.04 `glibc 2.35` environment via `RawLabLinux/Packaging/build-ubuntu22-appimage.sh`) plus `Shared/ai-models/catalog.json` (`ai-model-catalog.json`). **Release packages never bundle DualDn / Ansel / NAFNet model weights**; users download models on demand in-app (Intel macOS omits AI runtimes and controls).
   - **Pinned v2 external model manifests** (`Shared/ai-models/catalog.json`, `rawlab-ai-denoise-v2`):
     - `macos-arm64`: manifest SHA-256 `01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4` (`ansel_coarse_bayer.mlmodelc`, `ansel_coarse_xtrans.mlmodelc`, `ansel_fine.mlmodelc`, `raw.mlmodelc`, `blind_rgb.mlmodelc`, plus `Ansel-LICENSE.txt`, `DualDn-LICENSE.txt`, `NAFNet-LICENSE.txt`).
     - `windows-x64`: manifest SHA-256 `2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a` (`ansel_coarse_bayer.onnx`, `ansel_coarse_xtrans.onnx`, `ansel_fine.onnx`, `raw.onnx`, `blind_rgb.onnx`, plus `Ansel-LICENSE.txt`, `DualDn-LICENSE.txt`, `NAFNet-LICENSE.txt`).
   - **Clean Analog assets**: Desktop packages statically link RawLab Analog inside `lutools` and ship only the verified `Shared/AnalogAssets/` files (`film_pack_v4.rfilm`, `diffusion_catalog.roptics`), never legacy `film_pack_v3.rfilm` or a standalone `librawlab_analog.*` / `rawlab_analog.dll` (`scripts/ci/test_a6_license_audit.py`).
   - **CI vs release AI provisioning**: In CI full checks, `scripts/ci/ai-inputs.py` fetches and SHA-256-verifies the pinned `macos-arm64` / `windows-x64` package under `$RAWLAB_AI_SHARED_CACHE/ai-models/<manifest-sha256>/complete` (default `~/.cache/rawlab-ci`); hosted Intel full jobs run without AI models. In release mode, passing `RAWLAB_DUALDN_MODEL_DIR` / `-DualDnModel` runs `dualdn_probe --validate` at build time only and copies nothing into the package.

---

## 2. macOS: How to Build, Sign, and Generate Appcasts

### Prerequisites

- Fixed code-signing certificate and persistent Sparkle EdDSA key stored on the release machine (with offline backup).
- Local env loaded under `set +x` from `"$HOME/.config/rawlab/release-env.sh"`.

### Steps

1. Export the release inputs for the target architecture (`RAWLAB_ARCH=arm64` or `x86_64`):
   - `RAWLAB_RELEASE=1` (defaults `RAWLAB_RELEASE_VERSION` / `RAWLAB_RELEASE_BUILD` from `Shared/version.json`, failing if overrides differ).
   - `RAWLAB_CODESIGN_IDENTITY` (and optional `RAWLAB_CODESIGN_KEYCHAIN` for an isolated keychain).
   - `RAWLAB_UPDATE_CERTIFICATE_SHA256` (fixed self-signed leaf certificate SHA-256; for future Developer ID + notarization, keep EdDSA unchanged, remove `RAWLAB_UPDATE_CERTIFICATE_SHA256`, and set `RAWLAB_UPDATE_TEAM_ID`).
   - `RAWLAB_SPARKLE_PUBLIC_KEY` (base64 EdDSA public key).
   - For `arm64` only: `RAWLAB_DUALDN=1`, `RAWLAB_ONNXRUNTIME_ROOT` (1.23.2), and optionally `RAWLAB_DUALDN_MODEL_DIR` for build-time validation only. For `x86_64`, unset AI variables and set `RAWLAB_DUALDN=0` (`build.sh` rejects `RAWLAB_DUALDN=1` on `x86_64`).

2. Build and sign into a fresh version/build directory (existing outputs are rejected):

   ```bash
   RAWLAB_RELEASE=1 bash RawLabMac/build.sh
   ```

   **Expected output**: Inside-out strict code signing succeeds, `Contents/Resources/AI/DualDn` is absent, `Contents/Resources/ai-model-catalog.json` is present (`arm64`), `Contents/Resources/AnalogAssets/` contains only `film_pack_v4.rfilm` and `diffusion_catalog.roptics`, embedded Metal libraries and `HDRCanvas.metallib` succeed, and `ditto` produces `RawLab-Mac-<version>-<arch>.zip`.

3. Generate and verify the architecture-specific Sparkle appcast:

   ```bash
   python3 scripts/release/macos_appcast.py \
     --app "$SIGNED_APP" --archive "$RELEASE_ZIP" --arch "$RAWLAB_ARCH" \
     --private-key "$SPARKLE_PRIVATE_KEY_FILE" --sparkle-bin "$SPARKLE_BIN" \
     --notes "$RELEASE_NOTES" --output "appcast-$RAWLAB_ARCH.xml"
   ```

   **Expected output**: Both enclosure and feed are signed and verified against `$RAWLAB_SPARKLE_PUBLIC_KEY`. Feed URLs resolve to `latest/download/appcast-arm64.xml` and `appcast-x86_64.xml`; enclosures bind version-specific Release assets.

4. Run macOS update regression checks:

   ```bash
   bash RawLabMac/tests/updates/update-trust.sh
   bash RawLabMac/tests/updates/sparkle-adapter.sh
   ```

   Note: RawLab verifies ZIP size, SHA-256, and EdDSA signature, then downloads a second copy to verify code signature/certificate identity before marking ready (delta and non-ZIP updates are rejected).

---

## 3. Windows: How to Build, Sign, and Renew `windows-stable.json`

### Prerequisites

- Public trust JSON (`FeedUrl`: `https://github.com/dancancer/RawLab/releases/latest/download/windows-stable.json`, `PublicKey`: base64 P-256 SPKI, `PublisherKeySha256`: empty for signed-manifest mode or publisher fingerprint for Authenticode strict mode).
- Private P-256 PEM kept on the release host (never committed or left on remote signing hosts after use).

### Steps

1. Package the self-contained x64 release and Velopack artifacts (`Setup.exe`, `*-full.nupkg`, and `RawLab-Windows-<version>-x64.zip`):

   ```powershell
   ./RawLabWindows/build.ps1 -ReleasePackage `
     -UpdateTrustFile $PublicTrustJson -ReleaseOutput $NewOutputDirectory
   ```

   Pass `-OnnxRuntimeRoot` to reuse a verified ONNX Runtime DirectML 1.23.0 cache, optionally `-DualDnModel` for build-time validation only, and `-NoRumSdk` only for explicitly recorded offline validation builds.

   **Expected output**: `out\publish\AI\DualDn` and `rawlab_analog.dll` are absent; `out\publish\ai-model-catalog.json` and clean `AnalogAssets\` are present; pinned `vpk 1.2.161` produces `RawLab.Desktop-stable-Setup.exe`, `RawLab.Desktop-<version>-stable-full.nupkg`, and `RawLab-Windows-<version>-x64.zip`. **Do not upload** `RawLab.Desktop-stable-Portable.zip`, `RELEASES-stable`, `releases.stable.json`, or `assets.stable.json`.

2. Sign and verify `windows-stable.json` using the app's exact verifier:

   ```powershell
   $ExpirationUtc = [DateTimeOffset]::UtcNow.AddDays(365).ToString("o")
   dotnet run --project scripts/release/update-manifest -c Release -- sign `
     $PublicTrustJson $PrivatePem $FullNupkg $Version $Build $MinimumVersion `
     $ExpirationUtc $ReleaseNotes windows-stable.json

   dotnet run --project scripts/release/update-manifest -c Release -- verify `
     $PublicTrustJson windows-stable.json $FullNupkg $MinimumVersion
   ```

   **Expected output**: Private/public key agreement, P-256 signature, expiry, minimum version, package hash/size, embedded PE versions, and architecture all pass (`verify` never installs a package; strict mode also verifies Authenticode).

3. **How to renew `windows-stable.json` before expiry** (365-day UTC validity; renew **>= 30 days before `ExpiresAt`** even without a new binary):
   - Retain the same P-256 key, desktop version/build, minimum version, nupkg bytes/filename, and versioned URL. Re-sign into `windows-stable.json.new` with a fresh 365-day `$ExpirationUtc`, run `update-manifest verify`, then (after authorization) replace the `latest` Release asset:

   ```bash
   gh release upload "$LATEST_RELEASE_TAG" windows-stable.json \
     --repo dancancer/RawLab --clobber
   ```

   - Immediately fetch `https://github.com/dancancer/RawLab/releases/latest/download/windows-stable.json` and run `update-manifest verify` against the referenced nupkg. (If Release immutability blocks `--clobber`, publish an authorized maintenance Release carrying the renewed metadata before expiry.)

---

## Acceptance and publication

1. **Pre-publish runtime & hardware gates** (build/mock tests never substitute for real update, recovery, and GPU checks):
   - **Apple Silicon Core ML GPU gate (mandatory before publishing `arm64`)**: Run on a physical Apple Silicon Mac alongside real-launch in-app model download + AI denoise smoke:

     ```bash
     bash RawLabMac/tests/dualdn-api-package.sh
     ```

     `ai_session_memory`, `dualdn_native`, and `dualdn_api` are marked not applicable on hosted macOS VMs; this script fails if run on non-`arm64`, inside a VM, or if hardware Core ML inference is skipped.
   - **Updater & recovery invariants**: Verify with separate test keys against a prerelease source (existing `0.8.2` installations require one manual installation of the trusted seed). Healthy startup removes unreferenced complete backups and `.staging-<UUID>` directories older than 24 h, while preserving `IncompleteBackups/`, `RecoveryArchives/`, and active `Recoveries/` receipts.
2. **Draft Release upload and completeness**:
   - After explicit release authorization, create a **draft** GitHub Release and upload all packages, installers, signed appcasts, signed manifest, source archive, Linux third-party source bundle, and checksums.
   - Every stable Release eligible for `latest` (including mobile-only Releases) **must contain all three desktop update metadata assets**:
     - `appcast-arm64.xml`
     - `appcast-x86_64.xml`
     - `windows-stable.json`
   - For a mobile-only Release, carry forward the previous desktop's signed `appcast-*.xml` bytes unchanged, and carry forward `windows-stable.json` only if `>= 30` days remain (otherwise renew it against the existing desktop nupkg first). Keep the referenced versioned desktop archives/nupkg published on their original Release.
   - Linux has no update metadata. The app announces a new version only when the `latest` Release carries `RawLab-Linux-<version>-x86_64.AppImage` for that version.
3. **Post-publish live verification** (run immediately after publishing or replacing any metadata asset):

   ```bash
   verification_dir=$(mktemp -d)
   trap 'rm -rf "$verification_dir"' EXIT
   for asset in appcast-arm64.xml appcast-x86_64.xml windows-stable.json; do
     curl --fail --location --silent --show-error \
       -o "$verification_dir/$asset" \
       "https://github.com/dancancer/RawLab/releases/latest/download/$asset"
   done

   for arch in arm64 x86_64; do
     swift scripts/release/verify-sparkle.swift "$RAWLAB_SPARKLE_PUBLIC_KEY" \
       "$verification_dir/appcast-$arch.xml" feed
   done
   dotnet run --project scripts/release/update-manifest -c Release -- verify \
     "$PublicTrustJson" "$verification_dir/windows-stable.json" "$FullNupkg" "$MinimumVersion"
   ```

   **Gate check**: All three `latest/download/*` URLs return HTTP `200`, both appcasts verify against `$RAWLAB_SPARKLE_PUBLIC_KEY`, `windows-stable.json` verifies against `$PublicTrustJson` and `$FullNupkg` (run Authenticode strict check on Windows if enabled), and all referenced versioned package URLs remain downloadable with matching sizes and SHA-256 checksums.
