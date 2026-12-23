[CmdletBinding()]
param(
    [ValidateSet('DEBUG', 'RELEASE')]
    [string]$Target = 'RELEASE',
    [switch]$StageOnly,
    [switch]$UseMockConfig,
    [switch]$ResetNvram,
    [switch]$NoStage,
    [string]$QemuPath,
    [int]$MemoryMb = 1024
)

$ErrorActionPreference = 'Stop'
$DevKitRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\..\..'))
. (Join-Path $DevKitRoot 'Scripts\Common.ps1')

$paths = Get-DevKitPaths
$espDir = Join-Path $paths.Build 'UefiAiAgentEsp'
$appDir = Join-Path $espDir 'EFI\AiAgent'
$bootDir = Join-Path $espDir 'EFI\BOOT'

$ovmfCodeDebug = Join-Path $paths.Build ("OvmfX64\DEBUG_{0}\FV\OVMF_CODE.fd" -f $paths.Toolchain)
$ovmfVarsDebug = Join-Path $paths.Build ("OvmfX64\DEBUG_{0}\FV\OVMF_VARS.fd" -f $paths.Toolchain)
if ((Test-Path -LiteralPath $ovmfCodeDebug -PathType Leaf) -and (Test-Path -LiteralPath $ovmfVarsDebug -PathType Leaf)) {
    $ovmfCode = $ovmfCodeDebug
    $ovmfVars = $ovmfVarsDebug
}
else {
    $ovmfCode = Join-Path $paths.Build ("OvmfX64\{0}_{1}\FV\OVMF_CODE.fd" -f $Target, $paths.Toolchain)
    $ovmfVars = Join-Path $paths.Build ("OvmfX64\{0}_{1}\FV\OVMF_VARS.fd" -f $Target, $paths.Toolchain)
}

$doStage = $StageOnly -or (-not $NoStage)
if ($doStage) {
    $efiSrc = Join-Path $paths.Build ("UefiAiAgent\{0}_{1}\X64\UefiAiAgent.efi" -f $Target, $paths.Toolchain)
    if (-not (Test-Path -LiteralPath $efiSrc -PathType Leaf)) {
        Write-Error "UefiAiAgent.efi not found at $efiSrc. Build UefiAiAgentPkg.dsc first."
        exit 2
    }

    New-Item -ItemType Directory -Path $appDir -Force | Out-Null
    New-Item -ItemType Directory -Path $bootDir -Force | Out-Null
    New-Item -ItemType Directory -Path (Join-Path $appDir 'sessions') -Force | Out-Null
    New-Item -ItemType Directory -Path (Join-Path $appDir 'backups') -Force | Out-Null

    $staleVarsInEsp = Join-Path $espDir 'OVMF_VARS_RUN.fd'
    if (Test-Path -LiteralPath $staleVarsInEsp) {
        Remove-Item -LiteralPath $staleVarsInEsp -Force
    }

    Copy-Item -LiteralPath $efiSrc -Destination (Join-Path $appDir 'UefiAiAgent.efi') -Force
    Copy-Item -LiteralPath $efiSrc -Destination (Join-Path $bootDir 'BOOTX64.EFI') -Force

$iniDst = Join-Path $appDir 'agent.ini'
if ($UseMockConfig) {
    @(
        "[llm]",
        "api_url = http://10.0.2.2:8080/v1/chat/completions",
        "model = mock-uefi-agent",
        "api_key =",
        "[security]",
        "ca_cert_path = \EFI\AiAgent\cacerts.esl",
        "tls_verify = false",
        "read_only = false",
        "[agent]",
        "timeout_sec = 30",
        "max_steps = 8"
    ) | Set-Content -LiteralPath $iniDst -Encoding UTF8
}
elseif (-not (Test-Path -LiteralPath $iniDst -PathType Leaf)) {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'agent.ini.example') -Destination $iniDst -Force
}

$caDst = Join-Path $appDir 'cacerts.esl'
if (-not (Test-Path -LiteralPath $caDst -PathType Leaf)) {
    & $paths.Python (Join-Path $PSScriptRoot 'gen_cacerts.py') -o $caDst
}

$uiFontDst = Join-Path $appDir 'uifont.bin'
if (-not (Test-Path -LiteralPath $uiFontDst -PathType Leaf)) {
    & $paths.Python (Join-Path $PSScriptRoot 'gen_ui_fonts.py') -o $uiFontDst
}

$pinyinDst = Join-Path $appDir 'pinyin.bin'
if (-not (Test-Path -LiteralPath $pinyinDst -PathType Leaf)) {
    & $paths.Python (Join-Path $PSScriptRoot 'gen_pinyin_dict.py') -o $pinyinDst
}

$netDriversSrc = Join-Path $paths.Build ("UefiAiAgentNetDrivers\RELEASE_{0}\X64" -f $paths.Toolchain)
if (Test-Path -LiteralPath $netDriversSrc -PathType Container) {
    $drvDst = Join-Path $appDir 'Drivers'
    New-Item -ItemType Directory -Path $drvDst -Force | Out-Null
    $driverFiles = @(
        'UsbRndis.efi',
        'UsbCdcNcm.efi',
        'UsbCdcEcm.efi',
        'NetworkCommon.efi',
        'DpcDxe.efi',
        'SnpDxe.efi',
        'MnpDxe.efi',
        'ArpDxe.efi',
        'Ip4Dxe.efi',
        'Udp4Dxe.efi',
        'Dhcp4Dxe.efi',
        'Hash2DxeCrypto.efi',
        'TcpDxe.efi',
        'DnsDxe.efi',
        'HttpUtilitiesDxe.efi',
        'TlsDxe.efi',
        'HttpDxe.efi'
    )
    foreach ($df in $driverFiles) {
        $srcFile = Join-Path $netDriversSrc $df
        if (Test-Path -LiteralPath $srcFile -PathType Leaf) {
            Copy-Item -LiteralPath $srcFile -Destination (Join-Path $drvDst $df) -Force
        }
    }
}

"@echo off`r`nfs0:`r`n\EFI\AiAgent\UefiAiAgent.efi`r`n" | Set-Content -LiteralPath (Join-Path $espDir 'startup.nsh') -Encoding Ascii

Write-Output "Staged virtual ESP at: $espDir"
Write-Output "  - \EFI\AiAgent\UefiAiAgent.efi"
Write-Output "  - \EFI\BOOT\BOOTX64.EFI"
Write-Output "  - \EFI\AiAgent\agent.ini"
Write-Output "  - \EFI\AiAgent\cacerts.esl"
Write-Output "  - \EFI\AiAgent\uifont.bin"
Write-Output "  - \EFI\AiAgent\pinyin.bin"
}

if ($StageOnly) {
    exit 0
}

if ((-not (Test-Path -LiteralPath $ovmfCode)) -or (-not (Test-Path -LiteralPath $ovmfVars))) {
    Write-Error "OVMF TLS firmware not found. Run build_ovmf_tls.ps1 first."
    exit 2
}

$qemuExe = $null
$candidates = @(
    $QemuPath,
    $paths.Qemu,
    'D:\Program Files\qemu\qemu-system-x86_64.exe',
    'C:\Program Files\qemu\qemu-system-x86_64.exe',
    'C:\Program Files (x86)\qemu\qemu-system-x86_64.exe'
)
foreach ($c in $candidates) {
    if ($c -and (Test-Path -LiteralPath $c -PathType Leaf)) {
        $qemuExe = $c
        break
    }
}
if (-not $qemuExe) {
    $cmd = Get-Command qemu-system-x86_64 -ErrorAction SilentlyContinue
    if ($cmd) {
        $qemuExe = $cmd.Source
    }
}

if (-not $qemuExe) {
    Write-Warning "qemu-system-x86_64.exe was not found in Toolchain\qemu, PATH, or Program Files."
    Write-Output "To run in QEMU, place qemu-system-x86_64.exe (and its DLLs) in: $(Split-Path -Parent $paths.Qemu)"
    Write-Output "Then re-run: .\run_qemu.ps1"
    exit 3
}

$staleVarsInEsp = Join-Path $espDir 'OVMF_VARS_RUN.fd'
if (Test-Path -LiteralPath $staleVarsInEsp) {
    Remove-Item -LiteralPath $staleVarsInEsp -Force
}

$varsRuntime = Join-Path $paths.Build 'OVMF_VARS_RUN.fd'
$nvramState = 'preserved'
if ($ResetNvram -or (-not (Test-Path -LiteralPath $varsRuntime -PathType Leaf))) {
    Copy-Item -LiteralPath $ovmfVars -Destination $varsRuntime -Force
    $nvramState = 'fresh'
}

New-Item -ItemType Directory -Path $paths.BuildLogs -Force | Out-Null
$serialLog = Join-Path $paths.BuildLogs 'qemu-serial.log'
$debugconLog = Join-Path $paths.BuildLogs 'ovmf-debug-manual.log'
$netDebugLog = Join-Path $appDir 'netdebug.log'
$auditLog = Join-Path $appDir 'audit.log'
$espImg = Join-Path $paths.Build 'UefiAiAgentEsp.img'
$espImgScript = Join-Path $PSScriptRoot 'esp_img.py'

& $paths.Python $espImgScript pack $espDir $espImg --size-mb 64
if ($LASTEXITCODE -ne 0) {
    Write-Error "Failed to pack FAT32 ESP image at $espImg (exit $LASTEXITCODE)."
    exit $LASTEXITCODE
}

$qemuArgs = @(
    '-machine', 'q35',
    '-cpu', 'max',
    '-m', [string]$MemoryMb,
    '-vga', 'std',
    '-rtc', 'base=utc',
    '-device', 'virtio-rng-pci',
    '-device', 'qemu-xhci',
    '-device', 'usb-tablet',
    '-drive', ("if=pflash,format=raw,readonly=on,file={0}" -f $ovmfCode),
    '-drive', ("if=pflash,format=raw,file={0}" -f $varsRuntime),
    '-drive', ("format=raw,file={0}" -f $espImg),
    '-netdev', 'user,id=net0',
    '-device', 'virtio-net-pci,netdev=net0',
    '-serial', ("file:{0}" -f $serialLog),
    '-debugcon', ("file:{0}" -f $debugconLog),
    '-global', 'isa-debugcon.iobase=0x402'
)

Write-Output "Launching QEMU ($qemuExe)..."
Write-Output "  OVMF code  : $ovmfCode"
Write-Output "  OVMF vars  : $varsRuntime ($nvramState)"
Write-Output "  ESP image  : $espImg"
Write-Output "  Serial log : $serialLog"
Write-Output "  Debugcon   : $debugconLog"
Write-Output "  Net debug  : $netDebugLog"
Write-Output "  Audit log  : $auditLog"
try {
    & $qemuExe @qemuArgs
}
finally {
    if ((Test-Path -LiteralPath $espImg -PathType Leaf) -and (Test-Path -LiteralPath $espImgScript -PathType Leaf)) {
        & $paths.Python $espImgScript sync $espImg $espDir
    }
}
