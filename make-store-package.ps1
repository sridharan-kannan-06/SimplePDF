# Builds the Microsoft Store upload package (.msixupload) for the version set in
# SimplePDF\Package.appxmanifest. Run from PowerShell:   .\make-store-package.ps1
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$msbuild = & $vswhere -latest -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\amd64\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'Visual Studio (MSBuild) was not found.' }

$manifest = [xml](Get-Content "$root\SimplePDF\Package.appxmanifest")
$version = $manifest.Package.Identity.Version
Write-Host "Building SimplePDF $version for the Store..."

# The app must not be running from the build folder while it is rebuilt.
Get-Process SimplePDF -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$root\*" } | Stop-Process -Force

& $msbuild "$root\SimplePDF.sln" -t:Restore -p:RestorePackagesConfig=true -p:Configuration=Release -p:Platform=x64 -nologo -v:quiet
if ($LASTEXITCODE -ne 0) { throw 'Restoring NuGet packages failed.' }

& $msbuild "$root\SimplePDF.sln" -t:Rebuild -p:Configuration=Release -p:Platform=x64 `
    -p:GenerateAppxPackageOnBuild=true -p:UapAppxPackageBuildMode=StoreUpload `
    -p:AppxBundle=Always -p:AppxBundlePlatforms=x64 "-p:AppxPackageDir=$root\AppPackages\\" `
    -m -nologo -v:minimal
if ($LASTEXITCODE -ne 0) { throw 'The build failed.' }

$upload = Get-ChildItem "$root\AppPackages" -Recurse -Filter "*_${version}_*.msixupload" | Sort-Object LastWriteTime | Select-Object -Last 1
if (-not $upload) { throw 'The build succeeded but no .msixupload file was produced.' }
Write-Host ''
Write-Host "Done. Upload this file in Partner Center:" -ForegroundColor Green
Write-Host "  $($upload.FullName)"
