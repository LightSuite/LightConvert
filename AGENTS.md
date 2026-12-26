# LightConvert

Native Windows file converter of the LightSuite. One portable exe, no DLLs of its own, no network, no telemetry. Small and fast are features: every change says how many KB it adds.

## Rules

- Everything in English: interface, code, comments, documents and commits.
- C++17 and Win32, MinGW GCC UCRT64. No iostream, regex, filesystem, locale, std::thread or third-party libraries without a reason written down. Use Win32 threads, SRWLOCK and `snprintf`.
- `src/core` is logic without Windows, with tests. `src/platform` uses Windows. `src/ui` draws. `src/tests` has one file for each area.
- `scripts\build.bat` must end in `TEST_OK <n> checks` and `BUILD_OK`, without warnings. Set `LC_OUT` to build in another folder.
- Heavy DLLs (Media Foundation, Direct2D, Direct3D, WinRT) load only when a conversion needs them, with `system_function`. The app must start without them.
- COM interfaces declared or implemented by hand never go in an unnamed namespace: GCC believes that nobody implements them and makes calls that crash.
- Never replace or touch the file of the user. Outputs use `OutputFile` or `OutputSet`: temporary name first, then the first free name. A stopped or failed conversion leaves nothing behind.
- Do not trust any input: check every length and count before using it, put a limit on what a file can expand to, and never open what a file links to.
- When something is lost or approximated, say it with `Result::note`. An error says what happened and what to do, never only a code.
- When in doubt, data stays text. Never turn a value with leading zeros or more than 15 digits into a number, and never write text as a formula.
- `src/core/table.*` does not depend on the rest of the converter.
- Prefer `-Os`. A file that needs speed says `// build: -O2` in its first line, with a measurement that justifies it.
- Long work checks `job.cancelled()` and calls `job.report()`.
- No push, tag or release without being asked.

## Map

| Where | What |
|---|---|
| `src/core/format`, `routes` | Formats, detection by content, and which engine converts what |
| `src/core/job.h` | Contract between engines, command line and window |
| `src/platform/engines.h` | One function for each engine; `convert()` chooses |
| `src/platform/queue` | Conversions at the same time, with a limit for each kind |
| `src/platform/files` | Reading, and safe outputs |
| `src/core/table*`, `csv`, `json`, `xlsx` | Tables: reading, types and writing |
| `src/core/doc*`, `markdown`, `html`, `epub`, `plain` | Documents: every reader makes a `Doc`, every writer takes one |
| `src/core/pdf_file`, `pdf_font`, `pdf_page`, `pdf_picture` | Reading a PDF: its objects, letters, what a page paints, and pictures |
| `src/core/pdf_read`, `src/platform/pdf_text` | From what a page paints to a `Doc`: paragraphs, columns and tables |
| `src/platform/doc_pdf`, `pdf_fonts`, `pdf_render` | `Doc` to PDF, and pages of a PDF to images |
| `src/platform/webp` | WebP with the encoder of libwebp, without the parts that are not used |
| `src/platform/pdf_process` | The process without rights that draws PDF pages and slow SVG |
| `src/platform/crt` | Number functions of Windows instead of the ones of MinGW, that make threads wait |
| `src/platform/media*`, `src/core/pcm`, `ogg`, `gif_writer` | Sound and video |
| `src/core/video_plan` | Bits of a video, and the picture size and quality to fit in some MB |
| `src/core/hevc`, `src/platform/hevc_card`, `hevc_mft` | HEVC with the graphics card: headers, drawing, and the decoder for Media Foundation |
| `src/core/heif`, `src/platform/heic` | HEIC photos, as a decoder of WIC that draws with the card |
| `src/core/color_map` | HDR and wide colors to sRGB |
| `src/platform/archive`, `src/core/zip`, `tar`, `sevenz`, `rar` | Archives, that go from one to another without extracting |
| `third_party` | Code of others, with where it comes from and its license |
| `src/platform/cli` | `LightConvert.exe --to png files...` |
