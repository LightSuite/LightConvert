<p align="center">
  <img src="docs/screenshots/icon.png" width="96" height="96" alt="LightConvert icon">
</p>
<h1 align="center">LightConvert</h1>
<p align="center">
  <strong>A small, fast and private file converter for Windows.</strong><br>
  Images, documents, spreadsheets, audio, video and archives. One portable exe, no admin rights, nothing leaves your PC.
</p>
<p align="center">
  <a href="https://github.com/LightSuite/LightConvert/releases/latest"><img src="https://img.shields.io/github/v/release/LightSuite/LightConvert?style=for-the-badge&logo=github&label=release&color=2ea44f" alt="Latest release"></a>
  <a href="#building"><img src="https://img.shields.io/badge/Windows-10%2022H2%20%7C%2011%20x64-0078D4?style=for-the-badge&logo=windows&logoColor=white" alt="Windows 10 22H2 and Windows 11 x64"></a>
  <a href="#building"><img src="https://img.shields.io/badge/C%2B%2B-17-00599C?style=for-the-badge&logo=c%2B%2B&logoColor=white" alt="C++17"></a>
  <a href="#building"><img src="https://img.shields.io/badge/Framework-Win32-24292F?style=for-the-badge" alt="Win32"></a>
  <a href="#formats"><img src="https://img.shields.io/badge/Formats-44-0891B2?style=for-the-badge" alt="44 formats"></a>
  <a href="#speed"><img src="https://img.shields.io/badge/Exe-1.8%20MB-7C3AED?style=for-the-badge" alt="One exe of 1.8 MB"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/LightSuite/LightConvert?style=for-the-badge&color=blue" alt="MIT License"></a>
</p>
<p align="center">
  <a href="#features">Features</a> -
  <a href="#formats">Formats</a> -
  <a href="#speed">Speed</a> -
  <a href="#download">Download</a> -
  <a href="#what-can-be-lost">What can be lost</a> -
  <a href="#command-line">Command line</a> -
  <a href="#privacy">Privacy</a> -
  <a href="#building">Building</a>
</p>

LightConvert turns a file into another format with what Windows already has, plus a little code of its own: the exe has 1.8 MB, opens in the blink of an eye and uses 3 MB of memory while it waits. Open a file, choose the format and save. Your original file is never changed or replaced: if the name exists, the new file gets a number.

<p align="center">
  <img src="docs/screenshots/main-window.png" alt="A photo in the list, with a preview, the size and a Save button for each format" width="900">
</p>
<p align="center">
  <img src="docs/screenshots/pdf.png" alt="A PDF report with a preview of what comes out as Word, Excel, text, Markdown and CSV" width="900">
</p>
<p align="center">
  <img src="docs/screenshots/video.png" alt="A video of 165 MB made to fit in the 64 MB of WhatsApp: the result has 60 MB" width="900">
</p>
<p align="center">
  <img src="docs/screenshots/options.png" alt="The options of JPG next to a big preview, in the dark theme" width="900">
</p>

## Features

- **See it before you save it**: each format shows how the result looks and how much it takes.
- **PDF in both directions**: to Word, Excel, text, Markdown, HTML and images, and from documents, tables and photos.
- **Videos that fit where you send them**: choose WhatsApp, or how many MB an MP4 can take, and it finds the picture size and the quality.
- **Photos and videos of iPhone**: HEIC and HEVC open with the graphics card, without buying an extension.
- **Many files at once**: add them all, choose one format, and they are converted at the same time, as many as your PC can take.
- **Tables you can trust**: codes, phone numbers and dates that are not clear stay as they are. Nothing becomes a formula.
- **Honest**: when a conversion loses something, it says what.
- **Safe**: the original is never touched, and a conversion that stops leaves nothing behind.
- **Scripts**: the same exe works from the command line.
- **At home in Windows**: light and dark themes, your accent color, keyboard and screen readers.

## Formats

| From | To |
|---|---|
| PNG, JPG, GIF, BMP, TIFF, ICO, DDS, DNG, WebP\*, AVIF\*, HEIC\*, JPEG XL\* | PNG, JPG, WebP, GIF, BMP, TIFF, ICO, DDS, PDF. Animated GIF also to MP4 and WMV |
| SVG | PNG, JPG, WebP, BMP, ICO, PDF |
| PDF | DOCX, TXT, Markdown, HTML, and its tables to XLSX, CSV, TSV and JSON. PNG, JPG, WebP (each page is an image) |
| HTML, Markdown, TXT, DOCX, EPUB | PDF, HTML, Markdown, TXT, DOCX, PNG, JPG, WebP. The tables of HTML also to XLSX, CSV, TSV and JSON |
| XLSX, CSV, TSV, JSON, NDJSON | XLSX, CSV, TSV, JSON, NDJSON, HTML, Markdown, TXT, PDF, DOCX |
| MP3, WAV, FLAC, OGG, Opus, M4A, AAC, WMA, AIFF | MP3, WAV, FLAC, M4A, WMA |
| MP4, MOV, MKV (and WebM), AVI, WMV, 3GP | MP4, WMV, GIF, PNG, JPG (one picture), or only the sound: MP3, WAV, FLAC, M4A, WMA |
| ZIP, TAR, TAR.GZ, 7Z, RAR | ZIP, TAR, TAR.GZ, 7Z, or a list of the files: TXT, CSV, JSON |

\* These need something more to open. To write WebP nothing is needed:

| Format | Needs |
|---|---|
| HEIC | A graphics card that decodes HEVC, as almost all since 2016. Without it, HEIF Image Extensions and HEVC Video Extensions |
| WebP | WebP Image Extensions |
| AVIF | HEIF Image Extensions and AV1 Video Extension |
| JPEG XL | JPEG XL Image Extension |

The extensions are in Microsoft Store. All are free but HEVC Video Extensions.

Audio and video use the codecs of Windows, so what opens inside a MOV, MKV or AVI depends on them. HEVC, the video of iPhone and many cameras, uses the graphics card in the same way as HEIC photos; the kinds with 4:2:2 or 4:4:4 colors do not open. The colors of HDR videos become the usual ones, so they look right on any screen. Windows N editions need the Media Feature Pack. 7Z and RAR need the `tar.exe` of a recent Windows 11; ZIP, TAR and TAR.GZ do not. There is no way to write RAR: its compression belongs to WinRAR.

## Speed

Measured with the whole program, from the start to the end, on a Ryzen 9 9900X with Windows 11. Memory is the peak, with the processes that it starts.

| Conversion | Time | Memory |
|---|---|---|
| PDF of 771 pages to Word | 0.23 s | 22 MB |
| CSV of 80,000 rows to Excel | 0.26 s | 16 MB |
| Photo of 24 megapixels, JPG to PNG | 0.21 s | 59 MB |
| 50 photos of 24 megapixels to JPG of 1920 pixels | 0.39 s | 490 MB |
| 20 HEIC photos of 12 megapixels to JPG | 0.65 s | 438 MB |
| 4 minutes of WAV to MP3 | 0.88 s | 26 MB |
| 20 seconds of 1080p video to MP4 of 720p | 3.3 s | 633 MB |

The window opens in about 35 ms. While it waits it uses 3 MB of memory and no processor.

## Download

From [Releases](https://github.com/LightSuite/LightConvert/releases/latest):

- `LightConvert-v*-win64-setup.exe` installs for the current user, without administrator rights, in `%LOCALAPPDATA%\Programs\LightConvert`. Remove it from Windows Settings > Apps.
- `LightConvert-v*-win64.zip` is portable: unzip it and run `LightConvert.exe`.

The exe is not signed, so SmartScreen can show a warning the first time. Each file has its `.sha256` to check it.

Your settings are in `%APPDATA%\LightConvert`, also with the portable version. Delete that folder to leave no trace.

## What can be lost

Formats are different, and a conversion cannot keep what the new one does not have. When LightConvert knows that it lost something, it says so next to the result. The usual cases:

- **JPG** has no transparency (white behind it, or black if you choose) and loses some detail each time. **GIF** has 256 colors. **DDS** is compressed for textures.
- **WebP** made from a document keeps the pages of text without any loss, with whatever quality you choose. The quality is for the pages with photos or many colors.
- **PDF** only says where each letter goes, so the paragraphs, headings, lists, columns and tables are found by looking at the page. Check the result, above all the tables without lines. In a sheet, a table that goes on in the next pages is one table, also when there are other pages between if its rows are numbered. Headers, footers and page numbers that repeat are left out, and so are drawings and charts. A scanned page has no text to convert. If the author does not allow to copy the text, it needs the password of the author.
- **Documents** keep the text, headings, lists, tables, links and images, not the exact design. Complex web pages and Word files will look different. A PDF made here is a new document, not a copy of what Word prints.
- **Books** (EPUB) keep the order of their pages, their pictures, and the bold and italics of simple styles. The ones that a shop protects against copies (DRM) are not opened.
- **Spreadsheets** keep the values, not the formulas, charts or styles. CSV has no types: what is not clearly a number or a date stays as text, so codes such as `00123` do not change. Amounts with points, such as `6.200.000`, become numbers when some column of their table leaves no doubt about the point. Then `1.234` is also one thousand and something in the rest of the table, and a note says so: check it if the table has decimals with a point too.
- **Audio and video** are encoded again, which loses some quality, except to WAV and FLAC. Those do not bring back what an MP3 already lost. An MP4 with a limit of size loses more: the picture gets smaller when there is little room, and a note says it. If nothing that can be watched fits, it says how many MB it needs. In a long one with small text, such as a class, some of it can be hard to read. For WhatsApp the limit is 64 MB, the one of its help page for videos.
- **Archives** keep names, folders, dates and contents. Links and special files are skipped. ZIP keeps dates to two seconds and no Unix permissions. Names that are dangerous or not valid in Windows are changed. Archives with a password are not opened.

Check important results before you delete the original.

## Command line

```powershell
LightConvert.exe --to jpg --quality 85 --out C:\converted photo.png drawing.svg | Out-Host
LightConvert.exe --to mp4 --size whatsapp class.mp4 | Out-Host
```

`--help` shows every option, and `--formats` every conversion. It writes the path of each new file to the standard output, and notes and errors to the standard error.

| Exit code | Meaning |
|---|---|
| 0 | Everything was converted |
| 1 | Some file failed |
| 2 | Wrong arguments |

LightConvert is a program with windows, so PowerShell and cmd do not wait for it. Use a pipe, as above, or wait for the process:

```powershell
$p = Start-Process LightConvert.exe -ArgumentList '--to pdf report.docx' -Wait -PassThru
$p.ExitCode
```

In a `.bat` file, use `start /wait "" LightConvert.exe --to pdf report.docx` and then `%ERRORLEVEL%`.

## Privacy

No network, no telemetry, no account. Files are converted on your PC and stay there. Images and links of the internet inside a document are not downloaded. See [SECURITY.md](SECURITY.md) for how files that you do not trust are handled.

## Building

Needs MinGW-w64 UCRT64 (`g++` and `windres`) in the `PATH`, and libwebp: for example the packages `mingw-w64-ucrt-x86_64-gcc` and `mingw-w64-ucrt-x86_64-libwebp` of [MSYS2](https://www.msys2.org).

```powershell
.\scripts\build.bat
.\scripts\release-local.ps1
```

`build.bat` makes `build\LightConvert.exe` and runs the tests: it ends with `TEST_OK <n> checks` and `BUILD_OK`. `release-local.ps1` also makes the portable zip in `dist`, and the setup if [Inno Setup 6](https://jrsoftware.org/isinfo.php) is installed.

## Credits and license

MIT. See [LICENSE](LICENSE). Part of [LightSuite](https://github.com/LightSuite).

The code of others inside is [stb_vorbis](http://nothings.org/stb_vorbis/), by Sean Barrett and others (MIT or public domain), to read OGG, and the encoder of [libwebp](https://chromium.googlesource.com/webm/libwebp), of Google (BSD), to write WebP. See [THIRD-PARTY.txt](THIRD-PARTY.txt). The rest uses the image, media, PDF and drawing components of Windows, and its `tar.exe` ([libarchive](https://www.libarchive.org)) to compress and decompress 7Z and to decompress RAR.
