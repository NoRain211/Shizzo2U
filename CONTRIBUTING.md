# Contributing

Bug reports, fixes, tests and documentation are all welcome. Open
[an issue](https://github.com/NoRain211/Shizzo2U/issues) or ask on
[Discord](https://discord.gg/56TGGxZnE3) before starting something large.

## What never goes in the repository

- Game files, disc images, extracted assets or their filenames, saves, BIOS
  data or retail bytes.
- Generated game C. Never edit it by hand: fix the
  [lifter](https://github.com/NoRain211/xboxrecomp) and regenerate.
- Private paths, account files or local run logs.

Keep all of these under `private/`. The same applies to issues and pull
requests.

## Setting up and checking

[Development](docs/development.md) covers the toolchain and building from
source. The public checks need no game files:

```
python -m unittest discover -s tools -p "test_*.py"
python tools/public_export.py verify --require-public-tree
python tools/decomp_audit.py --clusters --check
```

For runtime changes, also build `recomp-runtime` and run CTest. A passing test
does not show that the game works: say what you ran in the game and what you
did not.

## Pull requests

- One concern per pull request.
- List every new tracked file in `public-export.json`, and use LF line endings.
- Commit subjects are `type(scope): message`, under 72 characters, with `feat`,
  `fix`, `refactor`, `perf`, `chore`, `docs` or `test`.
- Replacing game logic with readable C? Read the
  [decompilation guide](docs/decomp-guide.md) first.

Contributions are licensed under [GPL-3.0-or-later](LICENSE). Code taken from
elsewhere keeps its notices; see [reuse](docs/reuse.md).
