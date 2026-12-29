# Only used on an ephemeral Win64 runner. No machine-wide installation.
$ErrorActionPreference = 'Stop'
if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_OS -ne 'Windows' -or
    !$env:RUNNER_TEMP -or !$env:GITHUB_ENV) { throw 'Windows GitHub Actions only.' }

$version = '1.4.350.0'
$sha256 = '855b27ba05d2d8119c5114c5d4ff870ca38f2c632b11e1bb9923b9b7e6ecfe7b'
$name = "vulkansdk-windows-X64-$version.exe"
$file = Join-Path $env:RUNNER_TEMP $name
$sdk = Join-Path $env:RUNNER_TEMP "vk-sdk-$version"
$ProgressPreference = 'SilentlyContinue'
Invoke-WebRequest -Uri "https://sdk.lunarg.com/sdk/download/$version/windows/$name" -OutFile $file -TimeoutSec 300
if ((Get-FileHash -Algorithm SHA256 -LiteralPath $file).Hash -ne $sha256) {
    throw 'Vulkan SDK checksum mismatch.'
}
$argsForSdk = "--root `"$sdk`" --accept-licenses --default-answer --confirm-command install copy_only=1"
$installer = Start-Process -FilePath $file -ArgumentList $argsForSdk -Wait -PassThru -WindowStyle Hidden
if ($installer.ExitCode -ne 0) { throw "Vulkan SDK copy failed: $($installer.ExitCode)" }
foreach ($part in 'Include/vulkan/vk_layer.h','Lib/vulkan-1.lib','Bin/glslc.exe') {
    if (!(Test-Path -LiteralPath (Join-Path $sdk $part) -PathType Leaf)) { throw "Missing $part" }
}
"VULKAN_SDK=$sdk" | Out-File -FilePath $env:GITHUB_ENV -Encoding utf8 -Append
