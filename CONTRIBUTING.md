# Contributing

Thanks for helping. Start with the [README](README.md), the
[port status](docs/hwaoi/port-status.md) and the [development log](docs/hwaoi/current-work.md).
Use this repository's issues for reports about this fork.

## Nothing from the game

Never commit ROMs, keys, extracted game resources, generated game C, game-derived
binaries, shader payloads or caches, fonts, audio or movies. Do not attach these,
firmware or screenshots of the game to issues or pull requests. Addresses, hashes,
diagnostics and independently written patches and tests are welcome. Keep private
inputs and outputs under the ignored `work/`, `build/` or `generated/` folders, and
never modify the original NUP.

Run the content guard before committing:

```sh
python tools/check_content.py
python tools/check_content.py --staged
git config core.hooksPath .githooks
```

CI repeats the guard and its regression tests. Do not bypass a failing guard with
`--no-verify`.

## Code and tests

- `tools/hwaoi.py` is the entry point. Keep the exact profile and hash checks.
- Change `recomp/`; generated game C is never edited by hand.
- Do not carry over Bananza/TotK address patches, save paths or shader workarounds
  without HWAoI evidence. An unsupported path must fail visibly.
- Run the relevant tests and `python -m unittest discover -s tests/hwaoi -v`. Say
  which tests were skipped for a missing toolchain.
- Lifter changes need independent instruction/semantic tests and failure-path
  tests; successful generation or compilation is not proof of correctness.
- Keep generation, compilation, linking, boot, rendering and playability claims
  separate. A probe timeout is not a normal exit.
- Tools such as llvm-mingw, .NET, NuGet and shaderc are looked up in the folder
  named by `HWAOI_TOOLS` (default `F:\` on Windows), one folder per tool.

## Reusing code

- MIT, BSD, ISC, zlib and Apache-2.0 code may be copied with its header kept and a
  row in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) naming the source and commit.
- The project is GPL-3.0-or-later as a whole. GPL-3.0-compatible code (Eden,
  Eglantine, yuzu and the like) may be copied the same way. Files that came from
  TotK Recomp keep their MIT terms ([LICENSE-MIT](LICENSE-MIT)).
- `tools/vendor/` stays byte-identical to upstream.

## Reporting a problem

Include the version or commit, your OS, CPU, GPU and driver, the resolution and
frame-rate setting, where in the game it happens and how to reproduce it. Paste the
relevant part of the runtime log after checking it for personal paths. Do not upload
a whole report folder: it can contain shader payloads, memory captures and
screenshots of the game.

## Pull requests

Keep each change focused. Explain the problem, the resulting behaviour and how it
was tested. Preserve third-party copyright and license headers.
