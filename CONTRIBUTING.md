# Contributing

Help is welcome, above all on platforms other than Linux with AMD, which is what gets tested.

- **Never commit game content**: no code, assets, shaders, keys, firmware, or generated files made from them. That
  includes pasted disassembly beyond the few lines needed to explain a fix. It all lives in `private/`.
- Nothing in the port may contact a service, Nintendo's or anyone else's.
- Fix causes, not symptoms: a missing service or instruction is implemented, not skipped for one call site.
- A change to the recompiler goes with a run of `tests/difftest.py`, which compares the recompiled code with an emulated
  CPU, instruction shape by instruction shape.
- Code taken from elsewhere must be under a licence compatible with MIT (so not GPL), with its source and commit noted in
  `THIRD_PARTY_NOTICES.md`.
- Commits in English, in [Conventional Commits](https://www.conventionalcommits.org) form.
