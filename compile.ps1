# Build SmartPack on Windows into build\ and test it. The Windows counterpart of compile.sh.
#
#   .\compile.ps1            build and test; offers to install what is missing
#   .\compile.ps1 -Deps      install what is missing without asking
#   .\compile.ps1 -NoDeps    never install anything, only say what is missing
#
# Needs: Python 3.8+, CMake and a C++17 compiler (Visual Studio Build Tools, or MinGW's
# g++ with mingw32-make or ninja). Missing ones are offered through winget.
# If PowerShell refuses to run this file:
#   powershell -ExecutionPolicy Bypass -File .\compile.ps1
param([switch]$Deps, [switch]$NoDeps)
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$build = Join-Path $here "build"

function Update-SessionPath {
    $env:Path = [Environment]::GetEnvironmentVariable("Path", "Machine") + ";" + [Environment]::GetEnvironmentVariable("Path", "User")
}
function Test-Command($name) { return [bool](Get-Command $name -ErrorAction SilentlyContinue) }

# the Python to run SmartPack with: @{ Exe = ...; Args = ... }, or $null
function Find-Python {
    foreach ($name in "py", "python", "python3") {
        $cmd = Get-Command $name -ErrorAction SilentlyContinue
        if (-not $cmd) { continue }
        $extra = @()
        if ($name -eq "py") { $extra = @("-3") }
        # the Microsoft Store's stub "python" fails this test, which is what we want
        & $cmd.Source @extra -c "import sys, lzma; sys.exit(sys.version_info < (3, 8))" 2>$null
        if ($LASTEXITCODE -eq 0) { return @{ Exe = $cmd.Source; Args = $extra } }
    }
    return $null
}

# CMake arguments that select a compiler, or $null if there is none
function Find-Compiler {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $found = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($found) { return @{ Args = @() } }     # CMake's own default finds Visual Studio
    }
    if (Test-Command g++) {
        if (Test-Command mingw32-make) { return @{ Args = @("-G", "MinGW Makefiles") } }
        if (Test-Command ninja) { return @{ Args = @("-G", "Ninja") } }
    }
    return $null
}

function Find-Missing {
    $list = @()
    if (-not (Find-Python)) { $list += @{ Name = "Python 3.8+"; Id = "Python.Python.3.12" } }
    if (-not (Test-Command cmake)) { $list += @{ Name = "CMake"; Id = "Kitware.CMake" } }
    if (-not (Find-Compiler)) { $list += @{ Name = "a C++ compiler (MinGW g++)"; Id = "BrechtSanders.WinLibs.POSIX.UCRT" } }
    return $list
}

# ---------------------------------------------------------------- requirements
$missing = @(Find-Missing)
if ($missing.Count -gt 0) {
    Write-Host ("Missing: " + (($missing | ForEach-Object { $_.Name }) -join ", "))
    if (-not (Test-Command winget)) {
        throw "winget was not found. Install them yourself: python.org, cmake.org, and Visual Studio Build Tools or MinGW-w64."
    }
    Write-Host "To install them, this script would run:"
    foreach ($m in $missing) { Write-Host ("  winget install --id " + $m.Id + " -e") }
    $go = [bool]$Deps
    if (-not $Deps -and -not $NoDeps -and [Environment]::UserInteractive) {
        $answer = Read-Host "Install them now? [Y/n]"
        $go = ($answer -eq "" -or $answer -match "^[yY]")
    }
    if ($go) {
        foreach ($m in $missing) {
            & winget install --id $m.Id -e --accept-package-agreements --accept-source-agreements
        }
        Update-SessionPath
        $missing = @(Find-Missing)
    }
    if ($missing.Count -gt 0) {
        Write-Host ("Still missing: " + (($missing | ForEach-Object { $_.Name }) -join ", "))
        throw "Cannot build yet. If you just installed something, open a new PowerShell window and run this again."
    }
}
$python = Find-Python
$pythonArgs = @($python.Args)

# ---------------------------------------------------------------- PySide6, for the window
function Test-PySide {
    $previous = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & $python.Exe @pythonArgs -c "import PySide6.QtWidgets" 2>&1 | Out-Null
    $ok = $LASTEXITCODE -eq 0
    $ErrorActionPreference = $previous
    return $ok
}
$gui = Test-PySide
if (-not $gui) {
    Write-Host "Missing: PySide6 (for the window)"
    Write-Host "To install it, this script would run:  python -m pip install --user PySide6-Essentials   (about 85 MB)"
    $go = [bool]$Deps
    if (-not $Deps -and -not $NoDeps -and [Environment]::UserInteractive) {
        $answer = Read-Host "Install it now? [Y/n]"
        $go = ($answer -eq "" -or $answer -match "^[yY]")
    }
    if ($go) {
        & $python.Exe @pythonArgs -m pip install --user PySide6-Essentials
        $gui = Test-PySide
    }
    if (-not $gui) { Write-Host "Building anyway; the window will not run until PySide6 is installed." }
}
$cmakeArgs = @((Find-Compiler).Args)

# ---------------------------------------------------------------- par2, for recovery data (optional)
# par2cmdline-turbo (GPL-2.0), from its own release, checked against this SHA-256. Not part of SmartPack.
$par2Url = "https://github.com/animetosho/par2cmdline-turbo/releases/download/v1.5.0/par2cmdline-turbo-1.5.0-win-x64.zip"
$par2Hash = "873a6f25822415f432224cc6f734407ca2732004184e002960fc68ed1e99c5d7"
$par2 = Join-Path $build "par2.exe"
if (-not (Test-Path $par2) -and -not (Test-Command par2)) {
    Write-Host "Missing: par2 (for recovery data)"
    Write-Host ("To get it, this script would download into build\:  " + $par2Url)
    $go = [bool]$Deps
    if (-not $Deps -and -not $NoDeps -and [Environment]::UserInteractive) {
        $answer = Read-Host "Download it now? [Y/n]"
        $go = ($answer -eq "" -or $answer -match "^[yY]")
    }
    if ($go) {
        $zip = Join-Path ([IO.Path]::GetTempPath()) ("par2-" + [guid]::NewGuid() + ".zip")
        try {
            [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
            Invoke-WebRequest -UseBasicParsing -Uri $par2Url -OutFile $zip
            if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne $par2Hash) { throw "the download does not match its SHA-256" }
            New-Item -ItemType Directory -Force $build | Out-Null
            Expand-Archive -Path $zip -DestinationPath $build -Force
        } catch {
            Write-Host ("Could not get par2: " + $_)
        } finally {
            Remove-Item $zip -ErrorAction SilentlyContinue
        }
    }
    if (-not (Test-Path $par2)) { Write-Host "Building anyway; everything but recovery data will work." }
}

# ---------------------------------------------------------------- build
$work = Join-Path $build ".work"
if (Test-Path $work) { Remove-Item -Recurse -Force $work }
New-Item -ItemType Directory -Force $work | Out-Null
try {
    Write-Host "Compiling..."
    & cmake -S $here -B $work @cmakeArgs
    if ($LASTEXITCODE -ne 0) { throw "CMake could not set up the build" }
    & cmake --build $work --config Release
    if ($LASTEXITCODE -ne 0) { throw "compilation failed" }

    $out = Join-Path $work "out"
    foreach ($f in "smartpack", "smartpack-gui", "smpk.py", "recovery.py", "selftest.py") { Copy-Item (Join-Path $here "src\$f") $out }

    if (Test-Path $par2) { Copy-Item $par2 $out }

    Write-Host "Testing..."
    # A program's error text must not stop the script before we can show it, so
    # stop treating it as an error just for this call.
    $previous = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    $log = & $python.Exe @pythonArgs (Join-Path $out "selftest.py") $out 2>&1 | ForEach-Object { "$_" }
    $code = $LASTEXITCODE
    $ErrorActionPreference = $previous
    if ($code -ne 0) { $log | ForEach-Object { Write-Host $_ }; throw "self-test failed" }

    # "smartpack" has no .exe, so a small launcher stands in for the command
    $launcher = '"' + $python.Exe + '" ' + ($pythonArgs -join " ") + ' "%~dp0smartpack" %*'
    Set-Content -Path (Join-Path $out "smartpack.cmd") -Value ("@echo off`r`n" + $launcher) -Encoding ASCII

    # pythonw (or pyw) runs the window without a console behind it
    $windowed = Join-Path (Split-Path $python.Exe) $(if ((Split-Path $python.Exe -Leaf) -eq "py.exe") { "pyw.exe" } else { "pythonw.exe" })
    if (-not (Test-Path $windowed)) { $windowed = $python.Exe }
    $launcher = 'start "" "' + $windowed + '" ' + ($pythonArgs -join " ") + ' "%~dp0smartpack-gui" %*'
    Set-Content -Path (Join-Path $out "smartpack-gui.cmd") -Value ("@echo off`r`n" + $launcher) -Encoding ASCII

    New-Item -ItemType Directory -Force $build | Out-Null
    foreach ($f in "tensorpack.exe", "smartpack", "smartpack-gui", "smpk.py", "recovery.py", "smartpack.cmd", "smartpack-gui.cmd") {
        Copy-Item (Join-Path $out $f) (Join-Path $build $f) -Force
    }
} finally {
    if (Test-Path $work) { Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue }
}
Write-Host "Built: $build\smartpack.cmd"
Write-Host "Run it from there: $build\smartpack.cmd --help"
Write-Host "The window: double-click $build\smartpack-gui.cmd"
