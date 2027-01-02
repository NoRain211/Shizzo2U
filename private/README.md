# Private Artifacts

This directory is ignored except for this README.

Use it for local-only inputs and generated artifacts such as:

- `default.xbe`
- extracted disc files
- Ghidra project directories
- patched test binaries
- xemu logs tied to private paths or data

- `doaxbv-path.txt`, the path to your DOAXBV disc (an `.iso` or a folder with
  `datahdd.afs` and `datadvd.afs`) for the swimsuits
- `doaxbv-suits.pack`, the swimsuit recipes unpacked from
  `recipes/doaxbv-suits.pack.gz`, and `doaxbv-accessories.pack`, the accessories'
- `doax2-suits.pack`, the swimsuits converted from your DOAX2 disc
- `suit-favorites.txt`, your favorite swimsuits per girl

Do not commit those files.

The public custody check permits this README and rejects every other tracked
path under `private/`.
