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
  <a href="LICENSE"><img src="https://img.shields.io/github/license/LightSuite/LightConvert?style=for-the-badge&color=blue" alt="MIT License"></a>
</p>
<p align="center">
  <a href="#formats">Formats</a> -
  <a href="#download">Download</a> -
  <a href="#what-can-be-lost">What can be lost</a> -
  <a href="#command-line">Command line</a> -
  <a href="#privacy">Privacy</a> -
  <a href="#building">Building</a>
</p>

LightConvert turns a file into another format with what Windows already has, plus a little code of its own: the exe has 1.7 MB, opens in the blink of an eye and uses 3 MB of memory while it waits. Open a file, choose the format and save. Your original file is never changed or replaced: if the name exists, the new file gets a number.

<p align="center">
  <img src="docs/screenshots/main-window.png" alt="A photo in the list, with a preview, the size and a Save button for each format" width="900">
</p>
<p align="center">
  <img src="docs/screenshots/options.png" alt="The options of JPG next to a big preview, in the dark theme" width="900">
</p>

## Formats

| From | To |
|---|---|
| PNG, JPG, GIF, BMP, TIFF, ICO, DDS, DNG, WebP\*, AVIF\*, HEIC\*, JPEG XL\* | PNG, JPG, WebP, GIF, BMP, TIFF, ICO, DDS, PDF. Animated GIF also to MP4 and WMV |
| SVG | PNG, JPG, WebP, BMP, ICO, PDF |
| PDF | DOCX, TXT, Markdown, HTML, and its tables to XLSX, CSV, TSV and JSON. PNG, JPG (each page is an image) |
| HTML, Markdown, TXT, DOCX, EPUB | PDF, HTML, Markdown, TXT, DOCX, PNG, JPG. The tables of HTML also to XLSX, CSV, TSV and JSON |
| XLSX, CSV, TSV, JSON, NDJSON | XLSX, CSV, TSV, JSON, NDJSON, HTML, Markdown, TXT, PDF, DOCX |
| MP3, WAV, FLAC, OGG, Opus, M4A, AAC, WMA, AIFF | MP3, WAV, FLAC, M4A, WMA |
| MP4, MOV, MKV (and WebM), AVI, WMV, 3GP | MP4, WMV, GIF, PNG, JPG (one picture), or only the sound: MP3, WAV, FLAC, M4A, WMA |
| ZIP, TAR, TAR.GZ, 7Z, RAR | ZIP, TAR, TAR.GZ, 7Z, or a list of the files: TXT, CSV, JSON |

\* Windows opens these with free or paid extensions of Microsoft Store. To write WebP nothing is needed:

| Format | Needs |
|---|---|
| WebP | WebP Image Extensions |
| HEIC | HEIF Image Extensions and HEVC Video Extensions |
| AVIF | HEIF Image Extensions and AV1 Video Extension |
| JPEG XL | JPEG XL Image Extension |

Audio and video use the codecs of Windows, so what opens inside a MOV, MKV or AVI depends on them; HEVC video needs HEVC Video Extensions. Windows N editions need the Media Feature Pack. 7Z and RAR need the `tar.exe` of a recent Windows 11; ZIP, TAR and TAR.GZ do not. There is no way to write RAR: its compression belongs to WinRAR.

## Download

From [Releases](https://github.com/LightSuite/LightConvert/releases/latest):

- `LightConvert-v*-win64-setup.exe` installs for the current user, without administrator rights, in `%LOCALAPPDATA%\Programs\LightConvert`. Remove it from Windows Settings > Apps.
- `LightConvert-v*-win64.zip` is portable: unzip it and run `LightConvert.exe`.

The exe is not signed, so SmartScreen can show a warning the first time. Each file has its `.sha256` to check it.

Your settings are in `%APPDATA%\LightConvert`, also with the portable version. Delete that folder to leave no trace.

## What can be lost

Formats are different, and a conversion cannot keep what the new one does not have. When LightConvert knows that it lost something, it says so next to the result. The usual cases:

- **JPG** has no transparency (white behind it, or black if you choose) and loses some detail each time. **GIF** has 256 colors. **DDS** is compressed for textures.
- **PDF** only says where each letter goes, so the paragraphs, headings, lists, columns and tables are found by looking at the page. Check the result, above all the tables without lines. Headers, footers and page numbers that repeat are left out, and so are drawings and charts. A scanned page has no text to convert. If the author does not allow to copy the text, it needs the password of the author.
- **Documents** keep the text, headings, lists, tables, links and images, not the exact design. Complex web pages and Word files will look different. A PDF made here is a new document, not a copy of what Word prints.
- **Books** (EPUB) keep the order of their pages, their pictures, and the bold and italics of simple styles. The ones that a shop protects against copies (DRM) are not opened.
- **Spreadsheets** keep the values, not the formulas, charts or styles. CSV has no types: what is not clearly a number or a date stays as text, so codes such as `00123` do not change. Amounts with points, such as `6.200.000`, become numbers when some column of their table leaves no doubt about the point. Then `1.234` is also one thousand and something in the rest of the table, and a note says so: check it if the table has decimals with a point too.
- **Audio and video** are encoded again, which loses some quality, except to WAV and FLAC. Those do not bring back what an MP3 already lost.
- **Archives** keep names, folders, dates and contents. Links and special files are skipped. ZIP keeps dates to two seconds and no Unix permissions. Names that are dangerous or not valid in Windows are changed. Archives with a password are not opened.

Check important results before you delete the original.

## Command line

```powershell
LightConvert.exe --to jpg --quality 85 --out C:\converted photo.png drawing.svg | Out-Host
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
