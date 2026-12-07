param(
    [Parameter(Mandatory=$true)][string]$Compiler,
    [ValidateSet('esp32s31','esp32s3')][string]$Target = 'esp32s31'
)
$ErrorActionPreference = 'Stop'
$model = if ($Target -eq 'esp32s3') { '397' } else { '470' }
$output = Join-Path $PSScriptRoot "build/$model"
& (Join-Path $PSScriptRoot '../build_app.ps1') -Compiler $Compiler -AppDirectory $PSScriptRoot -Target $Target -OutputDirectory $output
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$elf = Join-Path $output 'rotation_test.elf'
$manifest = [ordered]@{
    id = '5f9a53c134c64d458814520bd1a220bf'
    appId = 'rotation_test'
    name = '屏幕旋转测试'
    nameEn = 'Screen rotation test'
    description = '四向旋转、布局尺寸与触摸位置测试'
    descriptionEn = 'Four-way rotation, layout dimensions, and touch targets'
    installedName = 'rotation_test'
    version = '0.2.0'
    target = $Target
    abiVersion = 1
    size = (Get-Item -LiteralPath $elf).Length
    sha256 = (Get-FileHash -LiteralPath $elf -Algorithm SHA256).Hash.ToLowerInvariant()
}
[IO.File]::WriteAllText((Join-Path $output 'manifest.json'), ($manifest | ConvertTo-Json), [Text.UTF8Encoding]::new($false))
