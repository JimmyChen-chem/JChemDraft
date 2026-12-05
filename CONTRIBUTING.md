# Contributing to JChemDraft

Thank you for your interest in improving **JChemDraft**!

## Reporting Chemistry, Rendering, or Interoperability Bugs

When opening an issue, please include:

1. **JChemDraft version & OS** (plus GPU output from `./jchemdraft --probe-gpu` for rendering issues).
2. **Minimal reproducible input**: a small `.cdxml`, `.mol`/`.sdf`, SMILES string, or IUPAC name that triggers the issue.
3. **Expected vs. actual result**: for stereochemistry (`R`/`S`, `E`/`Z`), valence, exact mass, or IUPAC bugs, please include an independent reference (e.g., Standard InChI or IUPAC Blue Book rule).
4. **Whether `obabel` is installed** (`obabel -V`, or note if running without `obabel`).

## Development Workflow

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DJCHEMDRAFT_BUILD_TESTS=ON
cmake --build build --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure -V
```

Before submitting a pull request:
- Ensure `ldd build/jchemdraft | grep -i openbabel` produces **no output** (Open Babel must remain strictly process-isolated via `obabel` CLI).
- Verify all 13 verification suites in `test_core_and_gpu` pass with zero compiler warnings.
- If UI strings were added or changed, verify bilingual coverage:
  ```bash
  QT_QPA_PLATFORM=offscreen LANG=en_US.UTF-8 JCHEMDRAFT_I18N_REPORT=1 timeout 6 ./build/jchemdraft
  ```
  and confirm `untranslated strings 0`.
- Include `SPDX-FileCopyrightText` and `SPDX-License-Identifier: GPL-3.0-or-later` headers in new source files.

## License

By submitting a contribution to this repository, you agree that your contribution will be licensed under **`GPL-3.0-or-later`** (see [`LICENSE`](LICENSE)).
