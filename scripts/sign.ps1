#Requires -Version 5.1
<#
.SYNOPSIS
    Sign my_dock executables or MSI with the configured code-signing certificate.

.DESCRIPTION
    Signs the given files with signtool (SHA-256 + RFC3161 timestamp) and verifies each
    signature with `signtool verify /pa`. The certificate is selected by thumbprint from
    Cert:\CurrentUser\My; the private key must be available in that store.

    Thumbprint resolution:
    - -Thumbprint parameter, or
    - MYDOCK_SIGN_THUMBPRINT environment variable.
    signtool resolution:
    - -Signtool parameter, or
    - MYDOCK_SIGNTOOL environment variable, or
    - `signtool.exe` on PATH, or
    - the newest x64 signtool under Windows Kits\10\bin.

    A file already carrying a Valid signature from the same certificate is skipped unless
    -Force is passed. This makes calling the script from build.ps1 and package.ps1
    idempotent without re-timestamping the same binary twice.

    This script does not read .env itself: scripts\build.ps1 and scripts\package.ps1 load it
    through scripts\env.ps1 before calling here. When invoking manually, either dot-source
    env.ps1 first or pass -Thumbprint / set MYDOCK_SIGN_THUMBPRINT.

.PARAMETER Files
    Files to sign. Typically the three release executables and the MSI.

.PARAMETER Thumbprint
    SHA-1 thumbprint of the code-signing certificate in Cert:\CurrentUser\My.

.PARAMETER Signtool
    Optional full path to signtool.exe.

.PARAMETER TimestampServer
    RFC3161 timestamp server. Defaults to http://timestamp.digicert.com.

.PARAMETER Force
    Re-sign even when the file already has a valid signature from the same certificate.

.EXAMPLE
    .\scripts\sign.ps1 -Files .\build\release\my_dock.exe -Thumbprint 40FA... -Force

.EXAMPLE
    .\scripts\sign.ps1 -Files .\dist\my_dock-0.1.0-win64.msi
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string[]]$Files,

    [string]$Thumbprint = $env:MYDOCK_SIGN_THUMBPRINT,

    [string]$Signtool = $env:MYDOCK_SIGNTOOL,

    [string]$TimestampServer = 'http://timestamp.digicert.com',

    [switch]$Force
)

$ErrorActionPreference = 'Stop'

<#
.SYNOPSIS
    Locate signtool.exe.
.PARAMETER Explicit
    Explicit path from -Signtool.
#>
function Resolve-SigntoolPath
{
    param(
        [string]$Explicit
    )

    if (-not [string]::IsNullOrWhiteSpace($Explicit))
    {
        if (-not (Test-Path -LiteralPath $Explicit))
        {
            throw "指定的 signtool 不存在：$Explicit"
        }
        return (Resolve-Path -LiteralPath $Explicit).Path
    }

    $command = Get-Command signtool.exe -ErrorAction SilentlyContinue
    if ($command)
    {
        return $command.Source
    }

    $kitsRoot = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin'
    if (Test-Path -LiteralPath $kitsRoot)
    {
        $candidate = Get-ChildItem -LiteralPath $kitsRoot -Filter 'signtool.exe' -File -Recurse `
            -ErrorAction SilentlyContinue |
            Where-Object { $_.DirectoryName -match '\\x64$' } |
            Sort-Object -Property FullName -Descending |
            Select-Object -First 1
        if ($candidate)
        {
            return $candidate.FullName
        }
    }

    throw '找不到 signtool.exe：请安装 Windows SDK，或在 .env 里设置 MYDOCK_SIGNTOOL。'
}

<#
.SYNOPSIS
    Check whether a file already has a valid signature from the given certificate.
.PARAMETER Path
    File to inspect.
.PARAMETER ExpectedThumbprint
    Certificate thumbprint that must match the signer.
#>
function Test-SignedByThumbprint
{
    param(
        [string]$Path,
        [string]$ExpectedThumbprint
    )

    try
    {
        $signature = Get-AuthenticodeSignature -FilePath $Path -ErrorAction Stop
        return ($signature.Status -eq 'Valid' -and
            $null -ne $signature.SignerCertificate -and
            $signature.SignerCertificate.Thumbprint -eq $ExpectedThumbprint)
    }
    catch
    {
        # MSI 或系统不支持读取 Authenticode 时按未签名处理，交给 signtool 判断
        return $false
    }
}

if ([string]::IsNullOrWhiteSpace($Thumbprint))
{
    throw '未配置代码签名证书：请设置 .env 的 MYDOCK_SIGN_THUMBPRINT，或给 sign.ps1 传 -Thumbprint。'
}

$certificate = Get-Item -LiteralPath "Cert:\CurrentUser\My\$Thumbprint" -ErrorAction SilentlyContinue
if (-not $certificate)
{
    throw "在 Cert:\CurrentUser\My 找不到指纹为 $Thumbprint 的证书。先用 Get-ChildItem Cert:\CurrentUser\My -CodeSigningCert 查看。"
}
if (-not $certificate.HasPrivateKey)
{
    throw "证书 $Thumbprint 没有私钥，无法签名；请在本机当前用户证书存储中导入 PFX。"
}

$signtoolPath = Resolve-SigntoolPath -Explicit $Signtool
Write-Host "[sign] certificate: $($certificate.Subject) ($Thumbprint)"
Write-Host "[sign] signtool:    $signtoolPath"

foreach ($file in $Files)
{
    if ([string]::IsNullOrWhiteSpace($file))
    {
        continue
    }

    if (-not (Test-Path -LiteralPath $file -PathType Leaf))
    {
        throw "要签名的文件不存在：$file"
    }
    $fullPath = (Resolve-Path -LiteralPath $file).Path

    if (-not $Force -and (Test-SignedByThumbprint -Path $fullPath -ExpectedThumbprint $Thumbprint))
    {
        Write-Host "[sign] already signed: $fullPath"
        continue
    }

    & $signtoolPath sign /fd SHA256 /td SHA256 /tr $TimestampServer /sha1 $Thumbprint $fullPath
    if ($LASTEXITCODE -ne 0)
    {
        throw "签名失败（退出码 $LASTEXITCODE）：$fullPath"
    }

    & $signtoolPath verify /pa /q $fullPath
    if ($LASTEXITCODE -ne 0)
    {
        # 静默校验失败时再跑一次详细输出，日志里才能看到是哪一层证书链/时间戳出问题
        & $signtoolPath verify /pa /v $fullPath
        throw "签名校验失败（退出码 $LASTEXITCODE）：$fullPath"
    }

    Write-Host "[sign] signed and verified: $fullPath"
}
