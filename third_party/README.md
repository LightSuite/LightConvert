# Third party code

| File | What | From | License |
|---|---|---|---|
| `stb_vorbis.c` | Ogg Vorbis decoder, v1.25 | http://nothings.org/stb_vorbis/, by Sean Barrett and others; copied from LightMusic | MIT or public domain, at the end of the file |

The only change is the block at the top of the file: options that leave out what is not used, and no
`assert()`. From there on it is the copy of LightMusic, byte for byte. The fixes against damaged files that
its history lists (1.17, 1.23 to 1.25) are of its authors, not ours.
