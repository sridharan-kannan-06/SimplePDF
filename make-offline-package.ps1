# Builds an offline installer for PCs without internet (no Microsoft Store needed).
# Output: Offline\SimplePDF_<version>\ - copy that whole folder to a pendrive.
# On the other PC: right-click Install.ps1 > "Run with PowerShell".
# Run from PowerShell:   .\make-offline-package.ps1
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot

$manifest = [xml](Get-Content "$root\SimplePDF\Package.appxmanifest")
$version = $manifest.Package.Identity.Version
$publisher = $manifest.Package.Identity.Publisher

# Signing certificate: the subject must equal the Publisher in Package.appxmanifest.
$cert = Get-ChildItem Cert:\CurrentUser\My |
    Where-Object { $_.Subject -eq $publisher -and $_.HasPrivateKey -and $_.NotAfter -gt (Get-Date).AddDays(30) } |
    Sort-Object NotAfter | Select-Object -Last 1
if (-not $cert) {
    Write-Host "Creating a signing certificate for $publisher..."
    $cert = New-SelfSignedCertificate -Type Custom -Subject $publisher -KeyUsage DigitalSignature `
        -FriendlyName 'SimplePDF offline install' -CertStoreLocation Cert:\CurrentUser\My `
        -NotAfter (Get-Date).AddYears(3) `
        -TextExtension @('2.5.29.37={text}1.3.6.1.5.5.7.3.3', '2.5.29.19={text}')
}
Write-Host "Signing with certificate $($cert.Thumbprint) (valid until $($cert.NotAfter.ToString('d')))"

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$msbuild = & $vswhere -latest -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\amd64\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'Visual Studio (MSBuild) was not found.' }

Get-Process SimplePDF -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$root\*" } | Stop-Process -Force

$staging = "$root\x64\offlinepkg\"
& $msbuild "$root\SimplePDF.sln" -t:Restore -p:RestorePackagesConfig=true -p:Configuration=Release -p:Platform=x64 -nologo -v:quiet
if ($LASTEXITCODE -ne 0) { throw 'Restoring NuGet packages failed.' }
& $msbuild "$root\SimplePDF.sln" -t:Rebuild -p:Configuration=Release -p:Platform=x64 `
    -p:GenerateAppxPackageOnBuild=true -p:UapAppxPackageBuildMode=SideloadOnly -p:GenerateTestArtifacts=true `
    -p:AppxBundle=Always -p:AppxBundlePlatforms=x64 "-p:AppxPackageDir=$staging" `
    -p:AppxPackageSigningEnabled=true -p:PackageCertificateThumbprint=$($cert.Thumbprint) `
    -p:AppxPackageSigningTimestampServerUrl=http://timestamp.digicert.com -p:AppxPackageSigningTimestampDigestAlgorithm=SHA256 `
    -m -nologo -v:minimal
if ($LASTEXITCODE -ne 0) { throw 'The build failed.' }

$test = Get-ChildItem $staging -Directory -Filter "*_${version}_Test" | Select-Object -First 1
if (-not $test) { throw 'The build succeeded but produced no installer folder.' }

# Keep only what an x64 PC needs.
$out = "$root\Offline\SimplePDF_$version"
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory -Force "$out\Dependencies\x64" | Out-Null
Copy-Item "$($test.FullName)\*.msixbundle", "$($test.FullName)\*.cer", "$($test.FullName)\Add-AppDevPackage.ps1", "$($test.FullName)\Install.ps1" $out
Copy-Item "$($test.FullName)\Add-AppDevPackage.resources" $out -Recurse
Copy-Item "$($test.FullName)\Dependencies\x64\*" "$out\Dependencies\x64"

@"
SimplePDF $version - offline installer (no internet needed)

1. Copy this whole folder to the other PC (for example to the Desktop).
2. Right-click Install.ps1 and choose "Run with PowerShell".
3. When asked, allow it to install the certificate (it needs administrator rights once)
   and press Y / Enter to continue.
4. SimplePDF then appears in the Start menu.

If the Microsoft Store version of "Simple PDF Reader and PDF Tools" is already installed on
that PC, uninstall it first (Start > right-click the app > Uninstall).

If Windows says running scripts is disabled, open PowerShell in this folder and run:
    powershell -ExecutionPolicy Bypass -File .\Install.ps1
"@ | Set-Content "$out\README.txt" -Encoding utf8

Write-Host ''
Write-Host 'Done. Copy this folder to the pendrive:' -ForegroundColor Green
Write-Host "  $out"
