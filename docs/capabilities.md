# What Windows can do

LightConvert brings only two codecs: a reader of Ogg Vorbis and a writer of WebP. This is what a probe (`src/probe/probe.cpp`) found on
Windows 11, by writing and reading real files, and what the app does with it. Codecs change with
the edition of Windows and with extensions from the Microsoft Store, so the app asks again when
it needs one.

## Images (WIC)

| Format | Read | Write | Notes |
|---|---|---|---|
| PNG, JPEG, GIF, BMP, TIFF, DDS | yes | yes | |
| ICO | yes | own writer | WIC only reads it |
| DNG | yes | no | |
| WebP | with Webp Image Extensions | with libwebp | WIC has no encoder for it |
| HEIC | with HEIF and HEVC Video Extensions | no | HEIF alone opens the container and fails with `0xC00D5212` |
| AVIF | with HEIF and AV1 Video Extensions | no | see below |
| JPEG XL | with JPEG XL Image Extension | also with it | the app only reads it. Of an animated one, the first frame |
| JPEG XR | yes | yes | not in the app |

AVIF: the decoder of Windows ignores the color matrix that the file declares. A file with the
BT.601 matrix gives slightly different colors (200, 40, 40 becomes 214, 56, 38). The app does not
correct it.

## SVG (Direct2D)

Shapes, paths, transforms, gradients, clips, masks, filters and `style` attributes work.
`<style>` elements, `<text>` and `href` without the `xlink:` prefix do not, so
`src/core/svg_prepare` turns them into something that Direct2D understands. It works with a
software target: Direct3D is not needed.

## Audio and video (Media Foundation)

| | Read | Write |
|---|---|---|
| MP3, M4A (AAC), WAV, FLAC, WMA | yes | yes |
| AAC | yes | in M4A |
| AIFF, Ogg | not the container | no |
| MP4, WMV | yes | yes, H.264 and WMV |
| MOV, MKV, AVI, 3GP | yes | no |
| HEVC | with HEVC Video Extensions | no |

The app reads the AIFF and Ogg containers itself. Windows N has no Media Foundation until the
Media Feature Pack is installed: the DLLs load only when a conversion needs them, and the app
says what is missing.

## Documents

| | Result |
|---|---|
| PDF to image (`Windows.Data.Pdf`) | works, also with a software target |
| Microsoft Print to PDF without a dialog | not reliable (`0x80070003`), so the app writes PDF itself |
| Font subsets (`fontsub.dll`) | works |
| Text and tables of a PDF | Windows has nothing for it, so the app reads the PDF itself, with the ciphers of `bcrypt.dll` |
| JPEG 2000 and JBIG2 pictures inside a PDF | no, a note says that they were left out |

## Archives (`tar.exe`)

Windows 11 has bsdtar with libarchive. It reads and writes TAR, TAR.GZ, ZIP and 7Z. Older
versions of Windows 10 cannot write 7Z.

It also reads RAR, of version 5 and before, without passwords. It crashes with names that the code
page of Windows does not have, in 7Z and in RAR, so then it gets a copy with numbers for names.
Tested with files of RAR 7.11: every level, solid, BLAKE2, recovery data, copies and hard links;
and with files of the old format made by hand, stored and compressed. The old compression for text
(PPMd) is not tested, and neither are dictionaries of more than 4 GB.
