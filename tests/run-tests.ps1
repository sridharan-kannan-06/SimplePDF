# Builds and runs the engine tests (tests\EngineTests.cpp) against SimplePDF\Pdf.cpp and Images.cpp.
# Build the app once first (Release | x64): the tests use the C++/WinRT headers it generates.
#   powershell -ExecutionPolicy Bypass -File .\tests\run-tests.ps1
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$out = Join-Path $root 'x64\Tests'
$pdfium = Join-Path $root 'packages\bblanchon.PDFium.Win32.159.0.8152'
$winrt = Join-Path $root 'SimplePDF\Generated Files'
$interop = Join-Path $root 'packages\Microsoft.WindowsAppSDK.InteractiveExperiences.1.8.260708001\include'
if (-not (Test-Path "$winrt\winrt\Windows.Foundation.h")) { throw 'Build the app first (Release | x64) so the C++/WinRT headers exist.' }

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
New-Item -ItemType Directory -Force $out | Out-Null
Copy-Item "$pdfium\runtimes\win-x64\native\pdfium.dll" $out -Force

$sources = "`"$root\tests\EngineTests.cpp`" `"$root\SimplePDF\Pdf.cpp`" `"$root\SimplePDF\Images.cpp`""
$flags = "/nologo /std:c++20 /EHsc /O2 /MD /utf-8 /bigobj /W4 /external:anglebrackets /external:W0 /DNOMINMAX /DWINRT_LEAN_AND_MEAN " +
         "/I`"$root\SimplePDF`" /I`"$winrt`" /I`"$interop`" /I`"$pdfium\build\native\include`" " +
         "/Fo`"$out\\`" /Fe`"$out\EngineTests.exe`""
$libs = "/link `"$pdfium\build\native\lib\win-x64\pdfium.dll.lib`" windowsapp.lib ole32.lib windowscodecs.lib"
$env:PATH = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer;$env:PATH" # vcvars looks for vswhere
cmd /c "`"$vcvars`" >nul && cl $flags $sources $libs"
if ($LASTEXITCODE -ne 0) { throw 'The tests did not compile.' }

& "$out\EngineTests.exe"
exit $LASTEXITCODE
