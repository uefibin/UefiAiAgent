[CmdletBinding()]
param(
    [ValidateSet('DEBUG', 'RELEASE')]
    [string]$Target = 'RELEASE',
    [int]$HostPort = 9527,
    [int]$GuestPort = 9527,
    [int]$MemoryMb = 1024,
    [switch]$ResetNvram,
    [switch]$StageOnly,
    [string]$QemuPath
)

$ErrorActionPreference = 'Stop'
$DevKitRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\..\..'))
. (Join-Path $DevKitRoot 'Scripts\Common.ps1')

$paths = Get-DevKitPaths
$espDir = Join-Path $paths.Build 'UefiMcpEsp'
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

$shellRel = Join-Path $paths.Build ("OvmfX64\RELEASE_{0}\X64\Shell.efi" -f $paths.Toolchain)
$shellDbg = Join-Path $paths.Build ("OvmfX64\DEBUG_{0}\X64\Shell.efi" -f $paths.Toolchain)
if (Test-Path -LiteralPath $shellRel -PathType Leaf) {
    $shellSrc = $shellRel
}
elseif (Test-Path -LiteralPath $shellDbg -PathType Leaf) {
    $shellSrc = $shellDbg
}
else {
    Write-Error "Shell.efi not found at $shellRel or $shellDbg."
    exit 2
}

$mcpSrc = Join-Path $paths.Build ("UefiAiAgent\{0}_{1}\X64\UefiMcpDxe.efi" -f $Target, $paths.Toolchain)
if (-not (Test-Path -LiteralPath $mcpSrc -PathType Leaf)) {
    Write-Error "UefiMcpDxe.efi not found at $mcpSrc. Build UefiAiAgentPkg.dsc first."
    exit 2
}

New-Item -ItemType Directory -Path $appDir -Force | Out-Null
New-Item -ItemType Directory -Path $bootDir -Force | Out-Null

Copy-Item -LiteralPath $shellSrc -Destination (Join-Path $bootDir 'BOOTX64.EFI') -Force
Copy-Item -LiteralPath $mcpSrc -Destination (Join-Path $appDir 'UefiMcpDxe.efi') -Force

$iniDst = Join-Path $appDir 'mcp.ini'
if (-not (Test-Path -LiteralPath $iniDst -PathType Leaf)) {
    "[mcp]`r`nport = $GuestPort`r`nread_only = false`r`nauto_connect_net = true`r`n" | Set-Content -LiteralPath $iniDst -Encoding Ascii -NoNewline
}

"@echo -off`r`nload fs0:\EFI\AiAgent\UefiMcpDxe.efi`r`n" | Set-Content -LiteralPath (Join-Path $espDir 'startup.nsh') -Encoding Ascii -NoNewline

$espImg = Join-Path $paths.Build 'UefiMcpEsp.img'
$espImgScript = Join-Path $PSScriptRoot 'esp_img.py'
& $paths.Python $espImgScript pack $espDir $espImg --size-mb 32
if ($LASTEXITCODE -ne 0) {
    Write-Error "Failed to pack FAT32 ESP image at $espImg (exit $LASTEXITCODE)."
    exit $LASTEXITCODE
}

Write-Output "Staged UEFIMCP virtual ESP at: $espDir"
Write-Output "  - \EFI\BOOT\BOOTX64.EFI     (from $shellSrc)"
Write-Output "  - \EFI\AiAgent\UefiMcpDxe.efi (from $mcpSrc)"
Write-Output "  - \EFI\AiAgent\mcp.ini"
Write-Output "  - \startup.nsh"
Write-Output "  - ESP image: $espImg"

if ($StageOnly) {
    exit 0
}

if ((-not (Test-Path -LiteralPath $ovmfCode -PathType Leaf)) -or (-not (Test-Path -LiteralPath $ovmfVars -PathType Leaf))) {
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
    exit 3
}

$varsRuntime = Join-Path $paths.Build 'OVMF_VARS_MCP.fd'
$nvramState = 'preserved'
if ($ResetNvram -or (-not (Test-Path -LiteralPath $varsRuntime -PathType Leaf))) {
    Copy-Item -LiteralPath $ovmfVars -Destination $varsRuntime -Force
    $nvramState = 'fresh'
}

New-Item -ItemType Directory -Path $paths.BuildLogs -Force | Out-Null
$serialLog = Join-Path $paths.BuildLogs 'qemu-mcp-serial.log'
$debugconLog = Join-Path $paths.BuildLogs 'ovmf-mcp-debug.log'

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
    '-netdev', ("user,id=net0,hostfwd=tcp:127.0.0.1:{0}-:{1}" -f $HostPort, $GuestPort),
    '-device', 'virtio-net-pci,netdev=net0',
    '-serial', ("file:{0}" -f $serialLog),
    '-debugcon', ("file:{0}" -f $debugconLog),
    '-global', 'isa-debugcon.iobase=0x402'
)

Write-Output "Launching QEMU ($qemuExe)..."
Write-Output "  OVMF code  : $ovmfCode"
Write-Output "  OVMF vars  : $varsRuntime ($nvramState)"
Write-Output "  ESP image  : $espImg"
Write-Output "  Host fwd   : 127.0.0.1:${HostPort} -> guest:${GuestPort}"
Write-Output "  Serial log : $serialLog"
Write-Output "  Debugcon   : $debugconLog"
try {
    & $qemuExe @qemuArgs
}
finally {
    if ((Test-Path -LiteralPath $espImg -PathType Leaf) -and (Test-Path -LiteralPath $espImgScript -PathType Leaf)) {
        & $paths.Python $espImgScript sync $espImg $espDir
    }
}
