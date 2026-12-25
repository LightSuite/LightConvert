# Conversions at the same time

How many conversions of each kind run together, and the measurements behind it. The limits are in
`lane_limit()` (`src/platform/queue.cpp`).

| Kind | At the same time |
|---|---|
| Images, data, documents, PDF, audio, archives | One for each logical processor |
| Video | One for each 4 logical processors, from 1 to 4 |

All kinds together never use more threads than logical processors. Three things also wait for memory:
big pictures, video encoders, and the processes that draw PDF pages. Each of these groups uses at
most a quarter of the memory of the computer, and one alone always goes on.

## Measurements

Computer with 24 logical processors and 64 GB of memory, Windows 11. Seconds for the whole batch,
and the most memory that the program and its processes used. The best of 2 runs; one run for video.

| Batch | 1 | 4 | 8 | 12 | 24 |
|---|---|---|---|---|---|
| 12 photos of 12 MP to PNG | 1.55 | 0.80 | 0.78 | 0.74 | |
| 12 photos of 12 MP to small JPG | 0.53 | 0.17 | 0.13 | 0.10 | |
| 24 workbooks of 3 MB to CSV | 2.45 | 0.69 | 0.44 | 0.36 | 0.24 |
| 24 CSV of 6 MB to XLSX | 5.92 | 1.58 | 0.89 | 0.69 | 0.49 |
| 24 documents to PDF | 1.80 | 0.61 | 0.42 | 0.40 | 0.36 |
| 12 PDF of 12 pages to PNG | 2.04 | 1.08 | 0.95 | 0.85 | |
| 24 PDF of 771 pages to DOCX | 6.00 | 1.82 | 1.08 | 0.84 | 0.79 |
| 24 songs of 4 minutes, WAV to MP3 | 20.17 | 5.79 | 3.51 | 2.73 | 2.04 |
| 24 songs of 4 minutes, MP3 to WAV | 7.76 | 2.27 | 1.45 | 1.23 | 1.25 |
| 24 songs of 4 minutes, WAV to FLAC | 13.64 | 4.63 | 3.47 | 4.01 | 3.21 |
| 24 ZIP of 2 MB to 7Z | 13.57 | 3.52 | 2.02 | 1.55 | 1.04 |

None of them gets slower with more, and the memory stays below 1.3 GB, so they use every processor.

| Video | 1 | 2 | 4 | 8 |
|---|---|---|---|---|
| 8 of 1080p, 20 s, to MP4 | 23.9 s, 1.0 GB | 15.0 s, 1.9 GB | 11.4 s, 3.9 GB | 11.9 s, 7.6 GB |
| 8 of 1080p, 20 s, to MP4 of 720p | 22.7 s, 0.6 GB | 13.5 s, 1.3 GB | 10.8 s, 2.5 GB | 10.3 s, 4.8 GB |
| 8 of 1080p, 6 s, to WMV | 25.1 s, 0.9 GB | 17.5 s, 1.8 GB | 14.9 s, 3.8 GB | 13.7 s, 7.2 GB |
| 4 of 4K at 60 fps, 3 s, to MP4 | 5.7 s, 3.2 GB | 5.1 s, 6.1 GB | 4.9 s, 11.9 GB | |

The encoders of Windows already use several processors for one video. More than 4 only takes memory.
With the program tied to fewer processors, 4 videos to 720p took:

| Logical processors | 1 | 2 | 4 |
|---|---|---|---|
| 4 | 7.5 | 6.9 | 7.0 |
| 8 | 4.8 | 3.8 | 3.9 |
| 16 | 4.7 | 2.8 | 2.5 |

Six batches of different kinds took 8.0 s one after another and 7.4 s all together, so different
kinds do not have to wait for each other.

## What was wrong

The first time, 24 workbooks to CSV took 2.4 s one by one, 0.7 s in groups of 4 and 2.7 s all
together. The functions of MinGW that read and write numbers wait in one queue for the whole
program. `src/platform/crt.cpp` uses the ones of Windows, and now all together take 0.24 s. If a
kind gets slower with more conversions, look for something like this before lowering its limit.
