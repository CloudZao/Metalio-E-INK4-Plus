param(
    [Parameter(Mandatory=$true)][string]$Compiler,
    [Parameter(Mandatory=$true)][string]$AppDirectory,
    [ValidateSet('esp32s31','esp32s3')][string]$Target = 'esp32s31',
    [string]$OutputDirectory
)
$ErrorActionPreference = 'Stop'
$appPath = (Resolve-Path -LiteralPath $AppDirectory).Path
$name = Split-Path -Leaf $appPath
$sdk = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..\main\business\app_store')).Path
$common = Join-Path $PSScriptRoot 'common'
$source = Join-Path $appPath "$name.c"
$variant = Join-Path $appPath "${name}_397.c"
if ($Target -eq 'esp32s3' -and (Test-Path -LiteralPath $variant)) {
    $source = $variant
}
if (!(Test-Path -LiteralPath $source)) {
    throw "Application source not found: $source"
}
if (!$OutputDirectory) {
    $model = if ($Target -eq 'esp32s3') { '397' } else { '470' }
    $OutputDirectory = Join-Path $appPath "build/$model"
}
$outputPath = [IO.Directory]::CreateDirectory($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)).FullName
$output = Join-Path $outputPath "$name.elf"
$compilerDir = Split-Path -Parent $Compiler
$toolPrefix = (Split-Path -Leaf $Compiler) -replace 'gcc(?:\.exe)?$', ''
$machine = & $Compiler -dumpmachine
if ($LASTEXITCODE -ne 0) {exit $LASTEXITCODE}
if ($Target -eq 'esp32s3') {
    if ($machine -notlike 'xtensa*') { throw 'ESP32-S3 requires the Xtensa ESP32-S3 compiler.' }
    $architectureFlags = @('-mlongcalls', '-mtext-section-literals')
} else {
    if ($machine -notlike 'riscv32*') { throw 'ESP32-S31 requires the RISC-V compiler.' }
    $architectureFlags = @('-mabi=ilp32f', '-march=rv32imafc_zicsr_zifencei_zaamo_zalrsc_xesploop_xespv')
}
$prepare = Join-Path $appPath 'build_content.py'
if (Test-Path -LiteralPath $prepare) {
    $previousTarget = $env:XZ_APP_TARGET
    try {
        $env:XZ_APP_TARGET = $Target
        & python $prepare
        if ($LASTEXITCODE -ne 0) {exit $LASTEXITCODE}
    } finally {
        $env:XZ_APP_TARGET = $previousTarget
    }
}
# ESP32-S3 loads ELF text from PSRAM and rounds the executable section up to 4 bytes.
# A .rodata section that starts inside those padding bytes is then treated as code.
# Keep read-only data on a 4-byte boundary so string pointers stay in the data copy.
$alignSource = @()
$alignLink = @()
if ($Target -eq 'esp32s3') {
    $alignSource = @(Join-Path $common 'rodata_align.c')
    $alignLink = @('-Wl,--undefined=xz_rodata_align')
}
& $Compiler @architectureFlags -nostdlib -nostartfiles -ffreestanding -fPIC -shared -fdata-sections -ffunction-sections '-Wl,--gc-sections,-e,app_main,--strip-all' @alignLink -fvisibility=hidden -Os "-I$sdk" "-I$common" $source @alignSource -o $output
if ($LASTEXITCODE -ne 0) {exit $LASTEXITCODE}
$readelf = Join-Path $compilerDir ($toolPrefix + 'readelf.exe')
$allowed = @(Get-Content -LiteralPath (Join-Path $sdk 'app_runtime_math.def') | ForEach-Object {
    if ($_ -match '^XZ_APP_RUNTIME_MATH\((\w+),') { $Matches[1] }
})
$symbols = & $readelf --dyn-syms --wide $output
if ($LASTEXITCODE -ne 0) {exit $LASTEXITCODE}
foreach ($line in $symbols) {
    if ($line -match '\bUND\s+(\S+)\s*$' -and $Matches[1] -notin $allowed) {
        Remove-Item -LiteralPath $output -Force
        throw "Unsupported runtime symbol: $($Matches[1])"
    }
}
$icon = [IO.Path]::GetTempFileName()
try {
    & python (Join-Path $PSScriptRoot 'build_icon.py') (Join-Path $appPath 'icon.pbm') $icon
    if ($LASTEXITCODE -ne 0) {exit $LASTEXITCODE}
    $objcopy = Join-Path $compilerDir ($toolPrefix + 'objcopy.exe')
    & $objcopy --add-section ".xz.app.icon=$icon" --set-section-flags '.xz.app.icon=readonly,contents' $output
    if ($LASTEXITCODE -ne 0) {exit $LASTEXITCODE}
} finally { Remove-Item -LiteralPath $icon -Force }
$assets = Join-Path $appPath 'assets.bin'
if (Test-Path -LiteralPath $assets) {
    & $objcopy --add-section ".xz.app.assets=$assets" --set-section-flags '.xz.app.assets=readonly,contents' $output
    if ($LASTEXITCODE -ne 0) {exit $LASTEXITCODE}
}
Get-Item -LiteralPath $output | Select-Object Name,Length
