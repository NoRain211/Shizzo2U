# DOA2 Ultimate Native Port

The product is a native Windows, macOS and Linux host shell for Dead or Alive
Ultimate on Xbox, built from Disc 2: DOA2 Ultimate, and DOA1 Ultimate from the
same disc. Online play through the games' own DOA ONLINE pages, with rollback
netcode, is part of the port. Dashboard and update executables are separate
work.

The host shell contains game-independent code and public-safe tooling. The
game import transforms a user-owned disc into a private payload. Executables,
generated game logic, assets, saves and local evidence stay under `private/`.

The whole-program recomp is a temporary scaffold. The final goal is readable,
hand-written game-owned logic with native kernel, input, audio and graphics
services. Replace statically linked libraries at their API boundary.

Feature complete means every offline mode, media path, save flow and DOA ONLINE
flow on a verified disc revision works. Synthetic model tests establish only their
contracts. They do not establish game compatibility or functional parity.
