# Build the Windows x64 application with LLVM-MinGW and C++/WinRT headers.
[CmdletBinding()]
param(
    [string]$Compiler,
    [string]$Python,
    [string]$Output = (Join-Path $PSScriptRoot 'build\GX Glass.exe')
)

$ErrorActionPreference = 'Stop'

function Resolve-GXBuildTool {
    param([string[]]$Candidates, [string]$HelpText)
    foreach ($candidate in $Candidates) {
        $tool = Get-Command -Name $candidate -CommandType Application -ErrorAction SilentlyContinue |
            Select-Object -First 1
        if ($tool) { return $tool.Source }
    }
    throw $HelpText
}

# Resolve caller-supplied paths before changing the working directory.
if (!$Compiler) {
    $Compiler = Resolve-GXBuildTool -Candidates @(
        'x86_64-w64-mingw32-clang++.exe'
        'clang++.exe'
        (Join-Path $env:USERPROFILE 'program\Windhawk\Compiler\bin\clang++.exe')
        (Join-Path $env:ProgramFiles 'Windhawk\Compiler\bin\clang++.exe')
    ) -HelpText 'Install LLVM-MinGW with C++/WinRT headers or specify -Compiler.'
} else {
    $Compiler = Resolve-GXBuildTool -Candidates $Compiler -HelpText 'Cannot find the specified compiler.'
}
if (!$Python) {
    $Python = Resolve-GXBuildTool -Candidates @('py.exe', 'python.exe', 'python3.exe') -HelpText 'Install Python 3 or specify -Python.'
} else {
    $Python = Resolve-GXBuildTool -Candidates $Python -HelpText 'Cannot find the specified Python interpreter.'
}
$pythonArgs = @()
if ((Split-Path -Leaf $Python) -eq 'py.exe') { $pythonArgs += '-3' }

$Output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$buildDir = Join-Path $PSScriptRoot 'build'
$resource = Join-Path $buildDir 'GX.res'
[void][System.IO.Directory]::CreateDirectory($buildDir)
[void][System.IO.Directory]::CreateDirectory((Split-Path -Parent $Output))

Push-Location -LiteralPath $PSScriptRoot
try {
    & $Python @pythonArgs resources.py $resource
    if ($LASTEXITCODE -ne 0) { throw "Resource generation failed (exit code $LASTEXITCODE)." }

    $flags = @(
        '-target', 'x86_64-w64-mingw32', '-std=c++20', '-static', '-O2'
        '-DUNICODE', '-D_UNICODE', '-DWINVER=0x0A00', '-D_WIN32_WINNT=0x0A00'
        # Keep local C++/WinRT header paths and build timestamps out of the release.
        '-DWINRT_NO_SOURCE_LOCATION', '-Wl,--no-insert-timestamp'
        '-Wall', '-Wno-pragma-pack', '-municode', '-mwindows', '-s'
    )
    $libraries = @(
        '-lruntimeobject', '-lcoremessaging', '-ldwmapi', '-lole32'
        '-loleaut32', '-luuid', '-luser32', '-lgdi32', '-lshell32'
        '-lgdiplus', '-lversion', '-ldcomp'
    )
    & $Compiler @flags -o $Output main.cpp Blur.cpp Panel.cpp Lines.cpp $resource @libraries
    if ($LASTEXITCODE -ne 0) { throw "Compilation failed (exit code $LASTEXITCODE)." }
    Get-Item -LiteralPath $Output | Select-Object FullName, Length
} finally {
    Pop-Location
}
