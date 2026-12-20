# SimplePDF

A small, fast PDF reader and toolkit (organize, merge, split, convert) for Windows 10/11. Free and open source.
It is a packaged desktop app (WinUI 3, C++/WinRT) built on [PDFium](https://pdfium.googlesource.com/pdfium), the PDF engine used by Chrome.

**[Get it from the Microsoft Store](https://apps.microsoft.com/detail/9PM37CDPD82Z)** · [Report a problem](https://github.com/sridharan-kannan-06/SimplePDF/issues) · [Privacy](PRIVACY.md)

![Reading a PDF with the contents panel open](StoreAssets/Screenshots-v2.1/01-read.png)

- **Read**: pixel-sharp pages, zoom (buttons, Ctrl+wheel, pinch, Ctrl+Plus/Minus), fit width (Ctrl+0), fit page (Ctrl+1),
  100% (Ctrl+2), go to page (Ctrl+G), contents panel for the document's sections (Ctrl+B).
- **Pick up where you left off**: a start screen lists recent files with the page you stopped at; reopening a file
  scrolls back there. Recent files are also in the toolbar and in the taskbar jump list. Close a document with Ctrl+W.
- **Page colors**: white, sepia or night (light text on dark pages, colors kept recognizable).
- **Text**: select with the mouse, double-click a word, Ctrl+A, copy (Ctrl+C), find (Ctrl+F, Enter / Shift+Enter).
- **Links**: web links open in the browser, internal links jump to their target; Alt+Left goes back.
- **Annotate**: highlight (Ctrl+H), underline (Ctrl+U), strikethrough (Ctrl+Shift+X), sticky notes (Ctrl+Shift+N),
  freehand drawing with mouse or pen (Ctrl+Shift+D). Ctrl+Z undoes, Ctrl+S saves into the PDF as standard annotations
  that other readers show; right-click removes one.
- **Sign**: draw or type a signature once (kept only on this PC), then click or drag to place it on any page.
- **Read aloud** (Ctrl+Shift+U): Windows' built-in voices, offline; the spoken word is marked and kept in view.
  Pause, stop, change speed; right-click "Read aloud from here".
- **Print** (Ctrl+P), with page ranges.
- **Reading modes**: Focus mode (Ctrl+Shift+F) hides toolbar and menu; Zen mode (F11) is full screen. Esc or the corner button leaves.
- **Organize pages**: thumbnails of every page; rotate (Ctrl+R / Ctrl+Shift+R), delete, drag to reorder, undo (Ctrl+Z),
  save as a new PDF.
- **Merge**: add PDFs (picker or drag and drop), reorder, save as one file.
- **Split**: extract a page range like `1-3, 5, 10-8`, or save every page as its own file.
- **Images to PDF**: photos and scans, one per page, on A4, Letter or the picture's own size. JPEG photos are embedded
  unchanged (no quality loss, no size growth) and turned upright from their camera orientation.
- **PDF to images**: save pages as PNG or JPEG at 72, 150 or 300 dpi.
- **Password-protected PDFs** work everywhere; the app asks for the password.
- Opens `.pdf` files from Explorer ("Open with"); each file gets its own window.

## Build

Requirements: Visual Studio 2026 with the *Desktop development with C++* and *Universal Windows Platform development*
workloads (Windows SDK 10.0.26100 or newer). Everything else comes from NuGet.

1. Open `SimplePDF.sln`, choose **Release | x64**.
2. Right-click the solution > **Restore NuGet Packages** (first time only), then build and run (Ctrl+F5).

The Store package is built with `make-store-package.ps1`; see [PUBLISHING.md](PUBLISHING.md).

**Tests.** `tests\EngineTests.cpp` checks the PDF engine and picture codecs without any UI (page lists, page colors,
PNG/JPEG round trips, pictures to pages, page rotation and composition). After building the app once, run:

```
powershell -ExecutionPolicy Bypass -File .\tests\run-tests.ps1
```

## Code map

| File | What it does |
|---|---|
| `Pdf.h/.cpp` | The PDF engine: everything that calls PDFium (render, text, links, contents, search, highlights, page composition, merge, pictures to pages, page colors). PDFium is not thread-safe, so all of it runs on one worker thread with three priority queues (`Pdf::Run`). |
| `Images.h/.cpp` | Picture files through the Windows Imaging Component: decode (with EXIF orientation), encode PNG/JPEG. |
| `Settings.h/.cpp` | App settings (theme, menu style, page color, voice, ink), with change listeners. |
| `Signature.h/.cpp` | The saved signature: smoothed hand strokes or typed text turned into vector outlines (DirectWrite). |
| `Shell.h/.cpp` | Window, title, full screen, file reading/writing, pickers, drag and drop, messages, and the shared "open a PDF and ask for its password" flow. |
| `Recent.h/.cpp` | Recent files and reading positions, kept in Windows' most-recently-used list (also feeds the jump list). |
| `FileList.h` | The reorderable file list shared by Merge and Images to PDF. |
| `ViewPage.xaml.cpp` | Reader: opening, page layout, rendering, zoom, page colors, shortcuts. |
| `ViewPage.Text.cpp` | Reader: selection, copy, find, links, contents panel. |
| `ViewPage.Output.cpp` | Reader: saving, printing. |
| `ViewPage.Start.cpp` | Reader: start screen, recent files, reading position, resizable contents panel. |
| `ViewPage.Annotate.cpp` | Reader: markup, notes, drawing, signatures, remove and undo. |
| `ViewPage.Speech.cpp` | Reader: read aloud with word-by-word marking. |
| `SettingsPage.*` | Settings: theme, closed-menu style, page color, voice and speed, saved signature, version. |
| `OrganizePage.*` | Organize tool: virtualized thumbnail grid, rotate / delete / reorder with undo. |
| `MergePage.*`, `SplitPage.*`, `ImagesToPdfPage.*`, `PdfToImagesPage.*` | The other tools. |
| `MainPage.*`, `App.*` | Navigation shell and start-up (file activation, command line). |

## Notes

- Dependencies come from NuGet (`packages.config`): Windows App SDK 1.8 (WinUI 3), C++/WinRT and
  `bblanchon.PDFium.Win32` (prebuilt PDFium). `pdfium.dll` is copied into the package by that NuGet package.
- Pages are laid out in physical pixels and each bitmap is drawn at exactly the size it is shown, which is what
  keeps text sharp. A zoom gesture first stretches the existing bitmaps, then the layout is redone at the new size.
- `ThirdPartyNotices.txt` holds the licenses of PDFium and the libraries inside it and ships in the package.
  Update it if the PDFium version changes its bundled libraries.

## How it stays fast

- **One PDF thread, three queues.** Pages on screen are drawn at high priority, neighbours and thumbnails at normal or
  low priority, and searches at low priority, so scrolling never waits behind a search.
- **Only nearby pages exist.** The reader creates elements for the visible pages plus one on either side; the
  Organize grid is virtualized and renders a thumbnail only when its tile is shown. Work queued for a page that has
  scrolled away is skipped before PDFium is called.
- **Exact pixels.** Each page bitmap is drawn at the size it is shown, in physical pixels, so no scaling blurs text.
  Very large zooms draw a soft whole page plus a sharp patch of just the visible area.
- **Stale results are dropped.** Every document and every page view carries a generation number; a render that
  finishes after the page was changed (new zoom, new page color, a highlight) is thrown away instead of shown.
- **No needless copies.** Files are read once into memory that PDFium reads lazily; JPEG photos go into PDFs byte for
  byte; saving highlights appends to the original file (incremental save).

## Changes

**2.1**: start screen with recent files and resume-reading (remove single files or clear the list); page colors
(sepia, night); annotations (underline, strikethrough, sticky notes, freehand drawing); Sign PDF; read aloud; Settings
page (theme, hide the closed menu completely, voice); resizable contents panel; pinch zoom stays centered; quieter
reading-mode exit button; Organize pages tool; Images to PDF; PDF to images; Close (Ctrl+W) and Show in folder; page
lists accept spaces and reverse ranges.

**2.0**: rewritten as a WinUI 3 desktop app on PDFium.

## License

[MIT](LICENSE). PDFium and the libraries inside it have their own licenses, in
[ThirdPartyNotices.txt](SimplePDF/ThirdPartyNotices.txt).
