# Compiles what changed and links the app and the tests (called by build.bat).
# LC_OUT chooses another output folder, so several copies can build at the same time.
# LC_FLAGS adds compiler options, for tests; give it a folder of its own.
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Set-Location $root
$out = if ($env:LC_OUT) { $env:LC_OUT } else { 'build' }
$exe = "$out\LightConvert.exe"
$testExe = "$out\LightConvert-tests.exe"
$res = "$out\LightConvert.res"

$full = [System.IO.Path]::GetFullPath((Join-Path $root $exe))
$open = Get-Process -Name LightConvert -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $full }
if ($open) {
    Write-Host "error: $exe is running (pid $($open[0].Id)). Close it before building."
    exit 1
}

# Size first. A file whose first line is "// build: -O2" adds that option, and must say why.
# The stack protector (20 KB) is a second line of defense: every engine reads files of strangers.
$flags = @('-Os', '-s', '-fstack-protector', '-ffunction-sections', '-fdata-sections', '-DUNICODE', '-D_UNICODE',
           '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00', '-DNTDDI_VERSION=0x0A00000B',
           '-Isrc', '-Isrc/core', '-Isrc/platform', '-Ithird_party')
if ($env:LC_FLAGS) { $flags += $env:LC_FLAGS -split ' ' }
$cxx = @('-std=c++17', '-fno-rtti', '-Wall', '-Wextra', '-Wno-cast-function-type')
$libs = @('-lole32', '-loleaut32', '-luuid', '-lwindowscodecs', '-luxtheme', '-lgdi32',
          '-luser32', '-lshell32', '-lshlwapi', '-lcomdlg32', '-lcomctl32', '-ladvapi32', '-limm32', '-lwebp')

New-Item -ItemType Directory -Force -Path "$out\obj" | Out-Null

function Test-Older([string]$file, [string[]]$inputs) {
    if (-not (Test-Path $file)) { return $true }
    $time = (Get-Item $file).LastWriteTimeUtc
    foreach ($i in $inputs) {
        if ((Test-Path $i) -and (Get-Item $i).LastWriteTimeUtc -gt $time) { return $true }
    }
    return $false
}

function Get-Sources([string[]]$patterns) {
    $patterns | ForEach-Object { Get-ChildItem $_ -File -ErrorAction SilentlyContinue } |
        ForEach-Object { $_.FullName.Substring($root.Length + 1) } | Sort-Object
}

$script:failed = $false
function Build-Objects([string[]]$sources) {
    $objects = @()
    $running = New-Object System.Collections.ArrayList
    foreach ($src in $sources) {
        $obj = "$out\obj\" + ($src -replace '[\\/:\.]', '_') + '.o'
        $dep = $obj -replace '\.o$', '.d'
        $objects += $obj
        $inputs = @($src, 'scripts\build-incremental.ps1')
        if (Test-Path $dep) {
            $inputs += ((Get-Content $dep -Raw) -replace '\\\r?\n', ' ' -replace '^[^ ]*:', '') -split '\s+' |
                Where-Object { $_ -and -not $_.EndsWith(':') }
        }
        if (-not (Test-Older $obj $inputs)) { continue }
        while ($running.Count -ge [Environment]::ProcessorCount) {
            Start-Sleep -Milliseconds 10
            foreach ($p in @($running)) {
                if ($p.HasExited) { if ($p.ExitCode) { $script:failed = $true }; $running.Remove($p) }
            }
        }
        Write-Host "  $src"
        $isC = $src.EndsWith('.c')
        $extra = if ((Get-Content $src -TotalCount 1) -match '^// build: (.*)$') { $Matches[1] } else { '' }
        $all = $flags + $(if ($isC) { @('-w') } else { $cxx }) + @($extra, '-MMD', '-MF', $dep, '-c', ($src -replace '\\', '/'), '-o', $obj)
        $info = New-Object System.Diagnostics.ProcessStartInfo $(if ($isC) { 'gcc' } else { 'g++' }), ($all -join ' ')
        $info.UseShellExecute = $false
        $info.WorkingDirectory = $root
        [void]$running.Add([System.Diagnostics.Process]::Start($info))
    }
    foreach ($p in $running) {
        $p.WaitForExit()
        if ($p.ExitCode) { $script:failed = $true }
    }
    return $objects
}

$shared = Build-Objects (Get-Sources @('src\core\*.cpp', 'src\platform\*.cpp', 'src\ui\*.cpp', 'third_party\*.c'))
$app = Build-Objects (Get-Sources @('src\main.cpp'))
$tests = Build-Objects (Get-Sources @('src\tests\*.cpp'))
if ($script:failed) { exit 1 }

if (Test-Older $res @('resources\LightConvert.rc', 'resources\lightconvert.ico', 'src\app_version.h', 'src\app.manifest')) {
    & windres -I src -I resources resources\LightConvert.rc -O coff -o $res
    if ($LASTEXITCODE) { exit 1 }
}

# The list of objects goes in a file: the command line has a limit.
function Invoke-Link([string]$file, [string[]]$inputs, [string[]]$options) {
    if (-not (Test-Older $file $inputs)) { return }
    Write-Host "  link $file"
    $list = "$file.txt"
    [System.IO.File]::WriteAllText((Join-Path $root $list), (($inputs -join "`n") -replace '\\', '/'))
    & g++ -s -static '-Wl,--gc-sections' @options -o $file "@$list" @libs
    if ($LASTEXITCODE) { exit 1 }
}
Invoke-Link $exe ($shared + $app + $res) @('-municode', '-mwindows', "-specs=$root\scripts\no-default-manifest.specs")
if ($tests) { Invoke-Link $testExe ($shared + $tests) @() }
Write-Host "  $exe $([Math]::Round((Get-Item $exe).Length / 1KB)) KB"
exit 0
