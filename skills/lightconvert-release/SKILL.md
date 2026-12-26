---
name: lightconvert-release
description: Version, package and publish LightConvert. Read it before changing the version, tagging or making a release.
---

# LightConvert release

Only when the user asks for it. Never push, tag or publish on your own.

## 1. Before

- `git grep -nIE "C:\\\\Users|D:\\\\Users|@gmail|AppData\\\\Local\\\\Temp"` finds nothing personal. Screenshots only show sample files.
- The table of formats in `README.md` agrees with `build\LightConvert.exe --formats`, and "What can be lost" with the notes of the engines.
- `SECURITY.md` still says the truth: it promises no network, no extraction to disk and limits.

## 2. Version

It is in two files, and the release stops if they do not agree with the tag:

- `src\app_version.h`: `MAJOR`, `MINOR`, `PATCH`, `ANSI` and `WIDE`.
- `src\app.manifest`: `assemblyIdentity`, with `.0` at the end.

`scripts\release-local.ps1 -CheckTag v<version>` checks all of it without building, and ends with `VERSION_OK`.

## 3. Package

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\release-local.ps1
```

It builds, runs the tests, refuses an exe over 2 MB and ends with `PACKAGE_OK`. In `dist`:

- `LightConvert-v<version>-win64.zip`: exe, README, LICENSE and SECURITY.
- `LightConvert-v<version>-win64-setup.exe`, only with Inno Setup 6. It installs for the user, without admin.
- A `.sha256` of each one.

Close LightConvert before building: the script does not close it for you.

Try the setup by hand: install, open from the Start menu, convert one file, install again over it, uninstall. Settings in `%APPDATA%\LightConvert` stay.

## 4. Publish

To update an action or Inno Setup, change the commit, or the version and its SHA-256, in `release.yml` and `ci.yml`. Take them from their official pages, never from memory. Before the first release, in the settings of the repository, protect the tags `v*` and ask for an approval in the environment `release`.

With the approval of the user: commit, `git tag v<version>`, push the branch and the tag. `release.yml` checks the versions and that the commit is in main, builds and packages in a job that can only read, and attests and publishes in another one. A published release never changes: a mistake needs a new version. Push the branch first and wait for CI in both Windows: a tag cannot be taken back.

The workflow writes the notes with the list of commits. Put the ones for people in their place: what is new, better and fixed, how to download it, and what is not tested. `gh release edit v<version> --notes-file dist\notes-v<version>.md`

Then look at the release: four files, `gh attestation verify` for the zip and the setup, and the exe of the zip opens, converts and shows the right version.

## Mistakes to avoid

- Changing `app_version.h` and not the manifest. It happened in other projects of the suite.
- Giving a build the options of tests: `release-local.ps1` clears `LC_FLAGS` and compiles everything again.
- `AppId` in `installer\LightConvert.iss` never changes, or updates become a second installation.
- A PowerShell line that calls the exe without a pipe does not wait for it, so its exit code is not the one of the conversion.
