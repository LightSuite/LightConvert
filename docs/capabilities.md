# What Windows can do

LightConvert brings only two codecs: a reader of Ogg Vorbis and a writer of WebP. For HEVC it
reads the headers and the graphics card does the rest. This is what a probe (`src/probe/probe.cpp`) found on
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
| HEIC | with the graphics card, or with HEIF and HEVC Video Extensions | no | HEIF alone opens the container and fails with `0xC00D5212` |
| AVIF | with HEIF and AV1 Video Extensions | no | see below |
| JPEG XL | with JPEG XL Image Extension | also with it | the app only reads it. Of an animated one, the first frame |
| JPEG XR | yes | yes | not in the app |

AVIF: the decoder of Windows ignores the color matrix that the file declares. A file with the
BT.601 matrix gives slightly different colors (200, 40, 40 becomes 214, 56, 38). The app does not
correct it.

## HEVC (Direct3D 11)

Windows sells its decoder of HEVC apart, but the driver of the graphics card already has one.
`src/core/hevc` reads the headers and says which pictures each one needs, `src/platform/hevc_card`
gives them to the card, and `src/platform/hevc_mft` is the decoder that Media Foundation sees. The
HEIF decoder of WIC does not use it, so `src/core/heif` and `src/platform/heic` read those photos.

- 18 videos of all kinds (8 and 10 bits, wavefronts, without loss, in layers, only with key pictures) gave
  the same numbers as FFmpeg in a card of NVIDIA and in one of AMD.
- 300 frames of 2160p: 1.2 s and 1.3 s of processor. H.264 with the decoder of Windows, that does
  not use the card: 1.5 s and 11.7 s.
- NVIDIA does not accept less than 144 pixels on a side. The next card of the computer is asked.
- Media Foundation forgets a decoder registered with `MFTRegisterLocal` when its last user calls
  `MFShutdown`, so each video registers it. Only the thread that opens the video gets it: what
  reads the tags of a file found it too, and with some damaged files it asked again for ever.
- Only 4:2:0. No card can say that the data inside of a picture is damaged.

HDR (PQ and HLG) and the colors of phones (Display P3) go to sRGB: white of paper is 203 nits,
half of the light stays as it is, and what is brighter gets closer to white up to 1000 nits.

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
| HEVC | with the graphics card, or with HEVC Video Extensions | no |

The H.264 encoder does not keep the size that it is asked: with variable bitrate it ended up to 50%
over, and only with constant bitrate it takes changes on the way. So, for a limit of size, the app
looks each second at what was used and gives the rest to what is left. The result takes between 93%
and 99% of the limit in one pass, with the same processor and memory as without a limit. When the
encoder cannot use so few bits, it stops and tries with a smaller picture.

The app reads the AIFF and Ogg containers itself. Windows N has no Media Foundation until the
Media Feature Pack is installed: the DLLs load only when a conversion needs them, and the app
says what is missing.

## Documents

| | Result |
|---|---|
| PDF to image (`Windows.Data.Pdf`) | works, also with a software target |
| Pages to WebP | with libwebp. Text without loss: at 150 dpi, 114 KB for each page instead of 223 KB in PNG and 530 KB in JPG |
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
