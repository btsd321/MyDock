#Requires -Version 5.1
<#
.SYNOPSIS
    Load my_dock local environment variables from .env into the current process.

.DESCRIPTION
    - Parses KEY=VALUE lines: blank lines and '#' comments are skipped, an optional
      "export " prefix and matching single/double quotes are stripped.
    - Applies defaults for optional variables (triplet, cmake, ninja).
    - Imports the MSVC environment from vcvars64.bat when cl.exe is not on PATH,
      so the Ninja preset can find the compiler.
    - Validates VCPKG_ROOT and warns about missing VS_INSTALL_DIR.

    Run it in the same shell session so the variables persist:
        . .\scripts\env.ps1

.PARAMETER EnvFile
    Path to the env file. Defaults to <repo>/.env

.PARAMETER NoVcVars
    Skip importing the MSVC environment.

.EXAMPLE
    . .\scripts\env.ps1
#>
[CmdletBinding()]
param(
    [string]$EnvFile = (Join-Path (Split-Path -Parent $PSScriptRoot) '.env'),
    [switch]$NoVcVars
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot

# 记录 .env 里的原始值：vcvars64.bat 会设置自己的 VCPKG_ROOT，之后要用 .env 覆盖回来
$fromEnv = @{}

# ---- 1. 读取 .env ----
if (-not (Test-Path -LiteralPath $EnvFile))
{
    Write-Warning "env file not found: $EnvFile"
    Write-Warning "copy .env.example to .env and fill in local paths"
}
else
{
    $loaded = 0
    foreach ($raw in Get-Content -LiteralPath $EnvFile -Encoding UTF8)
    {
        $line = $raw.Trim()
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        if ($line.StartsWith('#')) { continue }
        if ($line.StartsWith('export ')) { $line = $line.Substring(7).Trim() }

        $eq = $line.IndexOf('=')
        if ($eq -le 0) { continue }

        $name = $line.Substring(0, $eq).Trim()
        $value = $line.Substring($eq + 1).Trim()

        # 去掉成对引号，保留值里的空格与反斜杠
        if ($value.Length -ge 2)
        {
            $first = $value.Substring(0, 1)
            $last = $value.Substring($value.Length - 1, 1)
            if (($first -eq '"' -and $last -eq '"') -or ($first -eq "'" -and $last -eq "'"))
            {
                $value = $value.Substring(1, $value.Length - 2)
            }
        }

        Set-Item -Path "env:$name" -Value $value
        $fromEnv[$name] = $value
        $loaded++
    }
    Write-Host "[env] loaded $loaded variable(s) from $EnvFile"
}

# ---- 2. 默认值 ----
if (-not $env:VCPKG_DEFAULT_TRIPLET) { $env:VCPKG_DEFAULT_TRIPLET = 'x64-windows' }
if (-not $env:CMAKE_EXE) { $env:CMAKE_EXE = 'cmake' }

# 显式指定了 ninja 时，把它所在目录放到 PATH 前面
if ($env:NINJA_EXE -and (Test-Path -LiteralPath $env:NINJA_EXE))
{
    $ninjaDir = Split-Path -Parent $env:NINJA_EXE
    if ($ninjaDir) { $env:Path = "$ninjaDir;$env:Path" }
}

# ---- 3. 导入 MSVC 环境（Ninja 生成器需要 cl.exe 在 PATH 上）----
$cl = Get-Command cl.exe -ErrorAction SilentlyContinue
if (-not $cl -and -not $NoVcVars -and $env:VS_INSTALL_DIR)
{
    $vcvars = Join-Path $env:VS_INSTALL_DIR 'VC\Auxiliary\Build\vcvars64.bat'
    if (Test-Path -LiteralPath $vcvars)
    {
        Write-Host "[env] importing MSVC environment from vcvars64.bat"
        $settings = & cmd.exe /c "call `"$vcvars`" >nul 2>&1 && set"
        foreach ($entry in $settings)
        {
            if ($entry -match '^([^=]+)=(.*)$')
            {
                Set-Item -Path ("env:" + $matches[1]) -Value $matches[2]
            }
        }
    }
    else
    {
        Write-Warning "vcvars64.bat not found under VS_INSTALL_DIR: $vcvars"
    }
}

# ---- 4. 以 .env 为准，恢复被 vcvars64.bat 覆盖的变量 ----
foreach ($name in $fromEnv.Keys)
{
    Set-Item -Path ("env:" + $name) -Value $fromEnv[$name]
}

# ---- 5. 校验 ----
if (-not $env:VCPKG_ROOT)
{
    Write-Warning 'VCPKG_ROOT is not set: CMake configure will fail. Set it in .env'
}
elseif (-not (Test-Path -LiteralPath (Join-Path $env:VCPKG_ROOT 'scripts\buildsystems\vcpkg.cmake')))
{
    throw "VCPKG_ROOT does not look like a vcpkg checkout: $($env:VCPKG_ROOT)"
}

if ($env:VS_INSTALL_DIR -and -not (Test-Path -LiteralPath $env:VS_INSTALL_DIR))
{
    Write-Warning "VS_INSTALL_DIR does not exist: $($env:VS_INSTALL_DIR)"
}

if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue))
{
    Write-Warning 'cl.exe is not on PATH: Ninja configure may fail. Check VS_INSTALL_DIR or open a developer prompt.'
}

if ($env:VCPKG_ROOT)
{
    Write-Host "[env] VCPKG_ROOT=$($env:VCPKG_ROOT) triplet=$($env:VCPKG_DEFAULT_TRIPLET)"
}
