---
name: lightconvert-engineering
description: How to add a format or an engine to LightConvert, and mistakes that were already made. Read it before touching src/core or src/platform.
---

# LightConvert engineering

## Add a format

1. A row in `src/core/format.cpp`: name, extension, aliases, family, what it reads and writes.
   If the content identifies it, add it to `detect_format`, with a test.
2. `engine_for` in `src/core/routes.cpp` says which engine converts it, and the lists above it
   say the order of the cards.
3. The engine: one function `Result engine_x(const Job&)` in `src/platform`. It checks
   `job.cancelled()`, calls `job.report()`, writes with `OutputFile` or `OutputSet`, and says
   with `note` what was lost.
4. Its options go in `Options` (`src/core/job.h`), in the command line and in `options_view`.
5. Tests in `src/tests`, and the size of the exe before and after in the commit.

## Mistakes that were already made

- **COM classes in an unnamed namespace crash.** GCC sees that nobody in the file implements
  the interface, decides that the call cannot happen and removes it. Interfaces declared or
  implemented by hand go in the global namespace.
- `XmlReader`, `ZipReader` and the rest read from memory of someone else. A temporary string is
  gone before the first read. The test passed most of the times.
- A Source Reader of Media Foundation needs to be opened again to read another track.
- WIC turns EXIF orientations 5 and 7 the other way round from what their names suggest: 5 is
  Rotate270 with FlipHorizontal, 7 is Rotate90 with FlipHorizontal.
- WIC metadata groups (`/exif`, `/gps`) do not copy whole: go through their items.
- The decoders of WIC do not fail with a cut PNG or JPEG. They leave that part blank, so the
  app looks for the end of the file and says it.
- Gray pictures going to BMP need 24 bits: with an indexed format and no palette WIC hangs.
- `%TEMP%` can be redirected for a program that runs inside a packaged app. When Word or Excel
  must open a file for a test, write it in `build\`.
- `ucrt64\bin` goes at the end of the PATH: at the start it hides other tools with its own.

## Speed

- Measure first, with the machine at rest, and write the number next to the option or the code
  that needs it.
- How many conversions run at the same time is in `lane_limit` (`src/platform/queue.cpp`), and
  the measurements in `docs/parallelism.md`.
- The app starts in about 35 ms because nothing heavy loads before it is needed. Check the DLLs
  of the process after adding a library to the link.
