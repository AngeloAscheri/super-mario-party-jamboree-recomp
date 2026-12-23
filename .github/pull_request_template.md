### What

### Why / issue
<!-- Closes #... -->

### Tested
<!-- OS, GPU, how far the game gets and what you checked. "Not tested" is a valid answer. -->

### Checklist
<!-- Rules behind each item: CONTRIBUTING.md -->
- [ ] Based on current `main`; one topic per PR
- [ ] Nothing of the game: no code, assets, shaders or anything generated from them (`python3 tools/check_content.py` passes)
- [ ] The port stays offline
- [ ] Code taken from another project is MIT-compatible (not GPL) and named in `THIRD_PARTY_NOTICES.md`
- [ ] The unit tests pass (`ctest`); a recompiler change also passes `tests/difftest.py`
- [ ] AI-assisted: <!-- yes / no -->
