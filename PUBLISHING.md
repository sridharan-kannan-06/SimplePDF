# Releasing an update of SimplePDF to the Microsoft Store

The app is built for **x64** only. That covers every Intel/AMD Windows 10/11 PC; Windows on ARM PCs run it through
their built-in x64 emulation.

## 1. Set the version

Open `SimplePDF\Package.appxmanifest` and change `Version="2.1.0.0"` in the `<Identity ...>` line.
Every update needs a higher number than the one in the Store, and the last number must stay `0`
(for example `2.1.1.0`, `2.2.0.0`).

## 2. Build the Store package

Open PowerShell in the `D:\SimplePDF` folder and run:

```
powershell -ExecutionPolicy Bypass -File .\make-store-package.ps1
```

It restores the NuGet packages, builds Release x64 and prints the path of the file to upload:
`AppPackages\SimplePDF_<version>_x64_bundle.msixupload`.

Before uploading, try the build on your PC: open `SimplePDF.sln` in Visual Studio, choose **Release | x64** and
press **Ctrl+F5**. (If Windows says the Store version is already installed, uninstall "Simple PDF Reader and PDF Tools"
from Start first, or just test with the Store version after the update is live.)

## 3. Push the source to GitHub

Do this before submitting: the About section, the Store text and the privacy policy all link to files on the `main`
branch of <https://github.com/sridharan-kannan-06/SimplePDF>.

## 4. Submit in Partner Center

1. Go to <https://partner.microsoft.com/dashboard> > **Apps and games** > your app > **Update** (starts a new submission).
2. **Packages**: upload the new `.msixupload`. Remove the older package from the list so only the new one remains.
3. **Submission options** > *Restricted capabilities*: version 2 is a desktop app, so Partner Center asks why it
   uses `runFullTrust`. Paste:

   > SimplePDF is a packaged desktop (WinUI 3) application. Windows requires the runFullTrust capability for
   > packaged desktop apps. It is used only to run the app's own executable and its bundled PDF library (PDFium).
   > The app does not need administrator rights and only opens files the user chooses.

   You only need to do this once; later updates keep the answer.
4. **Properties**: set the privacy policy URL, website and support contact from the *Links* part of
   `StoreAssets\STORE-LISTING.md`.
5. **Store listings**: copy the texts from `StoreAssets\STORE-LISTING.md` and replace the screenshots with the ones in
   `StoreAssets\Screenshots-v2.1`. For a later version, update "What's new in this version" first.
6. **Submit to the Store**. Certification usually takes from a few hours to 3 business days. Existing users get the
   update automatically.

## Optional: Windows App Certification Kit

The Store runs its own checks, so this is optional. To run it yourself: Start > **Windows App Cert Kit** (needs
administrator rights) > *Validate Store App* > pick the installed app. The package must be installed first, which
needs a signed test package, so the simplest moment is right after the update is live in the Store.

## Updating the PDF engine

PDFium comes from the NuGet package `bblanchon.PDFium.Win32`. To move to a newer build, change its version in
`SimplePDF\packages.config` and in the `PkgPdfium` line near the top of `SimplePDF\SimplePDF.vcxproj`, rebuild and test.

## Files you should not lose or share

- `Package.StoreAssociation.xml` and `Package.appxmanifest`: hold your Store identity. Keep them.
- `*.pfx` files that Visual Studio may create: local signing keys. Don't commit or share them (`.gitignore` excludes them).
- `AppPackages\`, `x64\`, `packages\`: build output and downloads. Safe to delete; they are recreated.
