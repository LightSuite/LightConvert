# Builds, tests and packages: portable zip and, if Inno Setup is installed, the setup.
#   release-local.ps1 [-OutDir folder] [-RequireSetup] [-Iscc path of ISCC.exe]
#   release-local.ps1 -CheckTag v1.2.3    only checks that every version agrees
param(
    [string]$OutDir = '',
    [string]$CheckTag = '',
    [string]$Iscc = '',
    [switch]$RequireSetup
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

# The version is written in several places, and all of them must be the same.
$header = Get-Content (Join-Path $root 'src\app_version.h') -Raw
if ($header -notmatch 'LIGHTCONVERT_VERSION_ANSI\s+"(\d+\.\d+\.\d+)"') { throw 'src\app_version.h has no LIGHTCONVERT_VERSION_ANSI' }
$version = $Matches[1]
if ($header -notmatch 'LIGHTCONVERT_VERSION_WIDE\s+L"([^"]+)"' -or $Matches[1] -ne $version) { throw "LIGHTCONVERT_VERSION_WIDE is not $version" }
$parts = foreach ($name in 'MAJOR', 'MINOR', 'PATCH') {
    if ($header -notmatch "LIGHTCONVERT_VERSION_$name\s+(\d+)") { throw "src\app_version.h has no LIGHTCONVERT_VERSION_$name" }
    $Matches[1]
}
if (($parts -join '.') -ne $version) { throw "The numbers of src\app_version.h say $($parts -join '.') and its text $version" }
$manifest = Get-Content (Join-Path $root 'src\app.manifest') -Raw
if ($manifest -notmatch '<assemblyIdentity[^>]*?name="LightConvert"[^>]*?version="([^"]+)"') { throw 'src\app.manifest has no version' }
if ($Matches[1] -ne "$version.0") { throw "src\app.manifest has $($Matches[1]) and src\app_version.h $version" }
if ($CheckTag) {
    if ($CheckTag -cne "v$version") { throw "The tag $CheckTag is not v$version" }
    Write-Output "VERSION_OK $version"
    return
}

Write-Output "LightConvert ${version}: build, test and package"
# Nothing from a test build: neither its options nor what was compiled with them.
$env:LC_OUT = ''
$env:LC_FLAGS = ''
Remove-Item (Join-Path $root 'build\obj') -Recurse -Force -ErrorAction SilentlyContinue
& (Join-Path $root 'scripts\build.bat')
if ($LASTEXITCODE) { throw "The build failed with exit code $LASTEXITCODE" }
$exe = Join-Path $root 'build\LightConvert.exe'
$size = (Get-Item $exe).Length
if ($size -gt 2MB) { throw "LightConvert.exe has $size bytes and the limit is 2 MB" }

if (-not $OutDir) { $OutDir = Join-Path $root 'dist' }
$OutDir = (New-Item -ItemType Directory -Force -Path $OutDir).FullName
$name = "LightConvert-v$version-win64"

function Write-Hash([string]$file) {
    $hash = (Get-FileHash $file -Algorithm SHA256).Hash.ToLowerInvariant()
    [IO.File]::WriteAllText("$file.sha256", "$hash  $(Split-Path $file -Leaf)`n") # sha256sum does not accept CRLF
    Write-Output "$file ($([math]::Round((Get-Item $file).Length / 1KB)) KB)"
}

$zip = Join-Path $OutDir "$name.zip"
Compress-Archive -Path $exe, (Join-Path $root 'README.md'), (Join-Path $root 'LICENSE'), (Join-Path $root 'SECURITY.md'), (Join-Path $root 'THIRD-PARTY.txt') -DestinationPath $zip -CompressionLevel Optimal -Force
Write-Hash $zip

if ($Iscc -and -not (Test-Path $Iscc)) { throw "There is no $Iscc" }
if (-not $Iscc) { $Iscc = @(
    (Get-Command iscc -ErrorAction SilentlyContinue | Select-Object -First 1).Source
    (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe')
    (Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe')
    (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe')
) | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1 }
if ($Iscc) {
    & $Iscc /Qp "/DAppVersion=$version" "/O$OutDir" (Join-Path $root 'installer\LightConvert.iss')
    if ($LASTEXITCODE) { throw 'Inno Setup failed' }
    Write-Hash (Join-Path $OutDir "$name-setup.exe")
} elseif ($RequireSetup) {
    throw 'Inno Setup 6 is not installed'
} else {
    Write-Warning 'Inno Setup 6 is not installed: only the portable zip was made'
}
Write-Output "PACKAGE_OK $version"
