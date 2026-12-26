# Security Policy

## Reporting a vulnerability

Please do not open a public issue for security problems.

Use GitHub's private vulnerability reporting: open the repository **Security** tab and click **Report a vulnerability**. This sends the report privately to the maintainers.

Include as much detail as possible:

- Affected version (`LightConvert vX.Y.Z`) and Windows build.
- Steps to reproduce, or a file that shows the problem.
- Impact and any suggested fix.

## Supported versions

Only the latest released version receives security fixes.

## How files that you do not trust are handled

A converter opens files from anywhere, so every file is treated as hostile.

- **No network.** LightConvert makes no connections. What a document links to is not downloaded or opened.
- **No administrator rights.** It runs, and installs, as the current user.
- **System DLLs only from the Windows folder.** A DLL next to the exe or to your files is not loaded.
- **Own parsers with limits.** ZIP, TAR, gzip, the containers of 7Z and RAR, the text of PDF, books, HEIC photos, the headers of HEVC, and the text and office formats are read by code of this project that checks each length and count before using it, and limits how much a file can expand. The tests include cut and altered files.
- **Your files are not replaced.** A result is written with a temporary name and then gets the first free one. A conversion that fails or stops deletes it.

### Documents

- A document can ask for images that are next to it. Only the ones in its own folder or below are read, never through a link to another place, and a note says which ones are inside the result.
- Links that run something (`javascript:`, `file:` and others) are removed.
- To take the text of a PDF, LightConvert reads it with its own code and runs nothing that is inside: no scripts, actions or attached files. A page that would need too much work or memory is cut, and a note says so.
- The password of a PDF is only used for that conversion and is not saved. If the author does not allow to copy the text, LightConvert respects it.

### Archives

- Contents go from one archive to the other as a stream. They are **not extracted to disk**, so a name such as `..\..\file` has nowhere to go.
- The names of the new archive are safe for whoever extracts it: no absolute paths, drives, `..`, alternate data streams, device names (`CON`, `NUL`...), control characters or marks that reverse the text. Two names that Windows sees as the same get a number.
- Links and special files are skipped.
- When a file says two different names for the same data, or has something after its end, the result comes with a note.
- Folders more than 255 levels deep, or names that need too much memory, are refused.
- Files that expand to more than 8 GB and 200 times their size, that have entries over the same data, or more than 1,000,000 entries are refused.
- If Windows marked the original as downloaded from the internet, the new archive keeps the mark.

### What other code does

- 7Z is compressed and decompressed, and RAR is decompressed, by `%SystemRoot%\System32\tar.exe`. It runs hidden, with a full path and without a shell, gets only its own input and output, cannot use more than 3 GB of memory, and ends when LightConvert ends. It gets no file name from the archive in its command line. What it sends is not trusted: the names, kinds, sizes and checksums must be the ones that LightConvert read in the 7Z or RAR, or there is no result. A temporary copy, still compressed, can be next to the result while it reads.
- When it writes 7Z, `tar.exe` keeps compressed data in the temporary folder of the user until it ends.
- PDF pages, and SVG drawings that can be slow, are drawn by the components of Windows in another process of LightConvert, inside a container like the ones of the apps of Microsoft Store. It cannot open your files, use the network, read the clipboard or start programs: it only gets the PDF, to read, and an empty file for each page. All of these processes together use at most a quarter of the memory.
- Images, audio and video are decoded by the components of Windows, in the process of LightConvert. They are as safe as your Windows: keep it updated.
- HEIC photos and HEVC videos are drawn by the driver of the graphics card, through Direct3D 11. LightConvert checks their headers first. Keep the driver updated too.
- OGG is decoded by `stb_vorbis`, that is inside the exe. What was changed in it is in [third_party/README.md](third_party/README.md).

## Verifying a download

Each release file has a `.sha256`, and the files are attested by the workflow that built them:

```powershell
gh attestation verify LightConvert-v1.0.0-win64.zip --repo LightSuite/LightConvert
```
