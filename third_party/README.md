# Third party code

| File | What | From | License |
|---|---|---|---|
| `stb_vorbis.c` | Ogg Vorbis decoder, v1.25 | http://nothings.org/stb_vorbis/, by Sean Barrett and others; copied from LightMusic | MIT or public domain, at the end of the file |

There are two changes: the block at the top of the file, with options that leave out what is not used and
no `assert()`, and a check in `stb_vorbis_seek64()` instead of two of them, because a damaged file could
leave the start of the samples after their end. The rest is the copy of LightMusic, byte for byte. The fixes against damaged files that
its history lists (1.17, 1.23 to 1.25) are of its authors, not ours.
