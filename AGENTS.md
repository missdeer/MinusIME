# MinusIME

拼音减减 and 五笔减减 share a C++23 Windows TSF implementation in `MinusIME/src/`.
Start with `server.cpp` for registration, `service.cpp` for composition, `engine.cpp` for decoding
and prediction, or `skin*.cpp` for skin import and rendering.
See [prediction design](FusionWordPrediction.md) and [format notes](analysis/) as needed.

Use the root `.clang-format` and run `clang-tidy` with the root `.clang-tidy` and CMake's compilation database.
Keep generated build and deployment files out of commits.

## Verify the change

Use the [build and test instructions](MinusIME/README.md#构建和测试) from `MinusIME/`.

- **DLL** — Add a focused regression in `tests/engine_test.cpp`, `tests/tsf_test.cpp`, or
  `tests/skin_test.cpp` for behavior changes. Build and pass CTest on both x64 and x86.
- **Skins** — Confirm `skin` ran on both architectures. CMake only registers it if
  `../input-method-skins/` exists at configure time.
- **UI** — Reopen a host using the updated registered DLL and reproduce the affected interaction.
  Check the candidate window, status controls, or imported skin as applicable.
- **Combined package** — Run `.\deploy.bat check` on the staged files in `out/`.
  Running the script without arguments installs the IME. Install and uninstall require elevation.
  The combined and standalone versions share registration IDs.
- **Docs only** — Check changed links, paths, and commands against their sources.

If a check is blocked, finish the independent checks and identify what remains unverified and why.

## Commits and pull requests

Use a short imperative commit subject. In PRs, describe the behavior change, report check results,
link any related issue, and include screenshots for visual changes.
