[CmdletBinding()]
param(
    [ValidateSet('DEBUG', 'RELEASE')]
    [string]$Target = 'DEBUG',
    [int]$Threads = 0,
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'
$DevKitRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\..\..'))
. (Join-Path $DevKitRoot 'Scripts\Common.ps1')

$paths = Get-DevKitPaths
Initialize-DevKitWorkspace -Paths $paths
Set-DevKitEnvironment -Paths $paths | Out-Null

if ($Threads -le 0) {
    if ($paths.Threads -gt 0) {
        $Threads = $paths.Threads
    }
    else {
        $Threads = [Math]::Max(1, [Environment]::ProcessorCount)
    }
}

$ovmfDsc = Join-Path $paths.Projects 'UefiAiAgentPkg\OvmfAiAgentX64.dsc'
$ovmfFdf = Join-Path $paths.Projects 'UefiAiAgentPkg\OvmfAiAgentX64.fdf'
$timestamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$logPath = Join-Path $paths.BuildLogs ("ovmf-tls-$timestamp.log")

$cmdArgs = @(
    '/d', '/c', 'call',
    ('"{0}"' -f $paths.BuildWrapper),
    '-p', ('"{0}"' -f $ovmfDsc),
    '-f', ('"{0}"' -f $ovmfFdf),
    '-a', 'X64',
    '-b', $Target,
    '-t', $paths.Toolchain,
    '-n', [string]$Threads,
    '-D', 'NETWORK_TLS_ENABLE=TRUE',
    '-D', 'NETWORK_HTTP_ENABLE=TRUE',
    '-D', 'NETWORK_HTTP_BOOT_ENABLE=TRUE',
    '-D', 'NETWORK_ALLOW_HTTP_CONNECTIONS=TRUE'
)
if ($Clean) {
    $cmdArgs += '-c'
}

Write-Output "Building OVMF X64 ($Target / $($paths.Toolchain)) with TLS + HTTP enabled..."
Write-Output "Log: $logPath"

$prevPref = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
Push-Location $paths.Workspace
try {
    & $env:ComSpec @cmdArgs 2>&1 | Tee-Object -FilePath $logPath
    $exitCode = $LASTEXITCODE
}
finally {
    Pop-Location
    $ErrorActionPreference = $prevPref
}

if ($exitCode -ne 0) {
    Write-Error "OVMF TLS build failed with exit code $exitCode"
    exit $exitCode
}

$fvDir = Join-Path $paths.Build ("OvmfX64\{0}_{1}\FV" -f $Target, $paths.Toolchain)
Write-Output ""
Write-Output "OVMF TLS build succeeded:"
Write-Output "  OVMF.fd      : $(Join-Path $fvDir 'OVMF.fd')"
Write-Output "  OVMF_CODE.fd : $(Join-Path $fvDir 'OVMF_CODE.fd')"
Write-Output "  OVMF_VARS.fd : $(Join-Path $fvDir 'OVMF_VARS.fd')"
