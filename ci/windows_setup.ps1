# SPDX-FileCopyrightText: 2025 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

# The wheel cache key includes this script, so dependency changes refresh it.
$vcpkgRevision = '10541e317a660f4165ba4ac2851ab54a8d4577b1'
$vcpkgRoot = "$env:USERPROFILE/vcpkg"
Write-Host "Installing vcpkg ($vcpkgRevision)"

git init $vcpkgRoot
git -C $vcpkgRoot fetch --depth 1 https://github.com/microsoft/vcpkg.git $vcpkgRevision
git -C $vcpkgRoot checkout --detach FETCH_HEAD

# Request a fresh release redirect and verify the same pinned x64 tool.
$toolConfig = ConvertFrom-StringData (Get-Content "$vcpkgRoot/scripts/vcpkg-tool-metadata.txt" -Raw)
$toolRelease = $toolConfig.VCPKG_TOOL_RELEASE_TAG
# Update this digest if the pinned tool release changes.
$toolSha256 = '13b8175e99a884c5ad34249218754b45541a1a63f216e92603aee57a285ac741'
$vcpkgExe = Join-Path $vcpkgRoot 'vcpkg.exe'
$downloadNonce = [Guid]::NewGuid().ToString('N')
$downloadUrl = "https://github.com/microsoft/vcpkg-tool/releases/download/$toolRelease/vcpkg.exe?naja-bootstrap=$downloadNonce"
$downloadArgs = @(
    '--fail', '--location', '--retry', '3', '--retry-all-errors'
    '--connect-timeout', '30', '--max-time', '120'
    '--output', $vcpkgExe, $downloadUrl
)
& curl.exe @downloadArgs
if ((Get-FileHash $vcpkgExe -Algorithm SHA256).Hash -ne $toolSha256) {
    throw "SHA-256 mismatch for vcpkg tool release $toolRelease"
}
& $vcpkgExe version --disable-metrics
Set-Content -Value '' -Path "$vcpkgRoot/vcpkg.disable-metrics" -Force

# vcpkg validates each binary's ABI before reusing it from the restored cache.
$packages = @(
    'capnproto:x64-windows'
    'tbb:x64-windows'
    'boost-intrusive:x64-windows'
    'boost-dynamic-bitset:x64-windows'
    'boost-multiprecision:x64-windows'
    'boost-unordered:x64-windows'
    'boost-regex:x64-windows'
)
& "$vcpkgRoot/vcpkg.exe" install @packages

# Export for CMake
Add-Content $env:GITHUB_ENV "CMAKE_TOOLCHAIN_FILE=$env:USERPROFILE/vcpkg/scripts/buildsystems/vcpkg.cmake"
Add-Content $env:GITHUB_ENV "VCPKG_ROOT=$env:USERPROFILE/vcpkg"
