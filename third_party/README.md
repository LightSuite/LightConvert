# Third party code

| File | What | From | License |
|---|---|---|---|
| `stb_vorbis.c` | Ogg Vorbis decoder, v1.25 | http://nothings.org/stb_vorbis/, by Sean Barrett and others; copied from LightMusic | MIT or public domain, at the end of the file |

The encoder of [libwebp](https://chromium.googlesource.com/webm/libwebp) (BSD) is also inside of the exe. It is not
here: it comes already compiled in the package `mingw-w64-ucrt-x86_64-libwebp` of MSYS2 (measured with 1.6.0).
Windows cannot write WebP, and a photo has from two to four times fewer bytes than in JPEG. All of it
would add 660 KB. `src/platform/webp.cpp` has its own color conversion and takes the place of the parts that are
not used, so it adds 310 KB.

`stb_vorbis.c` has two changes: the block at the top of the file, with options that leave out what is not used and
no `assert()`, and a check in `stb_vorbis_seek64()` instead of two of them, because a damaged file could
leave the start of the samples after their end. The rest is the copy of LightMusic, byte for byte. The fixes against damaged files that
its history lists (1.17, 1.23 to 1.25) are of its authors, not ours.
