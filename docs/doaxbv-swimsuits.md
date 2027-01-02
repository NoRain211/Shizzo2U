# DOAXBV swimsuits

Every woman DOA2U shares with _Dead or Alive Xtreme Beach Volleyball_
(Kasumi, Tina, Helena, Lei Fang, Ayane and Hitomi) can wear any of her DOAXBV
swimsuits, selected before a match or switched during a fight. Christie (fighter `0x14`) is mapped
too when she is present in a fight. Each fighter keeps DOA2U's own animated
head, eyeballs, face morphs and hair physics, and from the neck down she wears
her DOAXBV body in the chosen suit. Tina, Lei Fang and Christie keep DOA2U's
live animated hands; Kasumi, Helena, Ayane and Hitomi use DOAXBV's bare hands
driven by DOA2U's live animated hand poses (with DOAXBV's fist/flat morphs as
fallback) so their first stock costume's gloves, hand armor and wrist bands do
not show.
Lisa has no DOA2U fighter.

The swimsuits are built on the fly from **your own DOAXBV disc**. No DOAXBV
data ships: the suit recipes (`recipes/doaxbv-suits.pack.gz`, in this
repository) hold only numbers and locations on the disc (see
[How it works](#how-it-works)). The pack holds 2,152 base recipes across its
seven girls (including Lisa's three exclusives on Helena's matching body), and
at load time every girl's character-exclusive swimsuits are refitted onto every
other supported fighter's body so all 328 DOAXBV swimsuits are available to each
fighter.

The disc's 166 hats, hair ornaments, animal ears, glasses, bracelets and shoes
come with the suits: see [Accessories](#accessories).

Swimsuits from _Dead or Alive Xtreme 2_ (Xbox 360) can be added too, with or
without a DOAXBV disc: see
[DOAX2 swimsuits and accessories](#doax2-swimsuits-and-accessories).

## Getting the swimsuits

You need DOA2U built and playing, and your own _Dead or Alive Xtreme Beach
Volleyball_ (Xbox) disc.

1. **Get your DOAXBV disc onto the PC**, either way:
   - a disc image (`.iso`) dumped from your disc; or
   - its extracted folder, the one holding `datahdd.afs` and `datadvd.afs`.
2. **Show the game where it is:**
   - **Windows, macOS, Linux, and Steam Deck:** open **Gameplay** > **Import
     Costumes** in the launcher and choose your DOAXBV `.iso` (or `datahdd.afs`
     in its extracted folder, or the folder itself on macOS);
   - **or in any launcher:** import the disc from **Jukebox** > **Import
     Disc**, or drop it on the launcher window, which also saves it for the
     swimsuits;
   - **or automatically on any platform:** put the `.iso` (with _xtreme_, _doax_
     or _beach_ in its name) in `private/`, write its path on the first line of
     `private/doaxbv-path.txt`, or set `RECOMP_DOAXBV_DISC` to the `.iso` or
     folder.

   A found disc is remembered in `private/doaxbv-path.txt`.
3. **Leave Swimsuits on** in the launcher (**Gameplay** page; it is on by
   default) and start the game. `tools/run_game.py` takes `--swimsuits` and
   `--no-swimsuits` to override the saved choice for one run.
4. **On offline Character Select**, pick a supported fighter, then press
   **Up** from **COS. 1** to reach **DOAXBV**. You can also
   [switch during a fight](#in-a-fight).

The suit recipes ship with the port (`recipes/doaxbv-suits.pack.gz`) and are
unpacked to `private/doaxbv-suits.pack` on first start. Without them or a
disc the game is unchanged. If nothing happens on L3, the game log in
`private/play-logs/` should show a `recomp costume inject: DOAXBV disc ...`
line; "not usable" or "unset" there means the disc was not found.

### Accessories

Each fighter can wear one each of **Headwear**, **Glasses**, **Wristwear** and
**Footwear**, from DOAXBV, DOAX2 or both. The first two go with any
costume, and the last two only with a swimsuit, since they would cut through
gloves and boots. Pick them on [Character Select](#on-character-select) or in the
[L3 menu](#in-a-fight). What each fighter wears is kept until the game closes.

DOAXBV's need nothing but its disc. Their recipes
(`recipes/doaxbv-accessories.pack.gz`) are unpacked to `private/` like the suits'.
They are named by kind and number, such as _Headwear 12 (DOAXBV)_.

### DOAX2 swimsuits and accessories

Choose or drop your DOAX2 `.iso` on **Game** > **Import Disc** in the launcher.
In the game, **PC SETTINGS** > **Gameplay** > **Costumes & Christie** adds it at
the next start. The import takes a minute or two and writes
`private/doax2-suits.pack` (about 285 MB) and `private/doax2-accessories.pack`
(about 90 MB); the game no longer needs the disc after that. An import from
before accessories, moving skirts or breast physics runs again by itself while its disc is still there. From a terminal:

```
python tools/import_doax2_swimsuits.py <DOAX2 ISO or folder>
```

Every DOA2U woman (Kasumi, Ayane, Hitomi, Lei Fang, Helena, Tina and Christie)
gets her own DOAX2 suits, each other's, Lisa's and Kokoro's, in every colour on
the disc. Character-exclusive DOAX2 suits are refitted onto every other
fighter's body at load time, so all seven fighters share the full DOAX2 catalog.
They share the **DOAXBV** row, with a **DOAX2** group of their own in the
browser, and everything below works the same for them. Suits are named by the
disc's own code, their colour's number and their owner, such as
_SP-E 1 Tina (DOAX2)_.

If your existing pack has 336 suits, run the terminal command above again to
add Christie's three CM-C colours; updating the game alone does not rebuild
that pack.

The disc's 176 hats, hair ornaments, glasses, bracelets and shoes come with
them as further [accessories](#accessories), placed for each fighter.

The launcher saves two choices in `private/launcher.json`:

| Key | Default | Effect |
|---|---|---|
| `swimsuits` | `true` | Turns the swimsuit switch on or off (the **Swimsuits** row). |
| `swimsuit_start_favorite` | `false` | Each fighter starts in her first favorite (**Start In Favorite**). |

## On Character Select

Press **Down** from the last unlocked costume or **Up** from the first
to open the costume browser: pages of 12 small pictures, one group at a time.
The groups are **Favorites**, **DOA2U**, **DOA1/DOA1U**, **DOA2 Hardcore**,
**DOA3**, **DOA4**, **Other**, then the swimsuits by the DOAXBV character who owns them
(**Kasumi's suits** and so on), **DOAX2**, and the accessories:
**Headwear**, **Glasses**, **Wristwear** and **Footwear**. Groups with nothing in them are skipped. The
first visit starts on the fighter's first favorite, or the first suit if there
are no favorites. Later visits start on the last suit confirmed for that
fighter and side during this session.

The pictures are drawn from your own disc and mod files while you browse, the
page on screen first, and are kept only in memory. A plain figure stands in
until a picture is ready.

| Action | Controller | Default keyboard |
|---|---|---|
| Previous or next suit on the DOAXBV row | Left / Right | Left / Right |
| Reopen the list from the DOAXBV row | X | A |
| Random suit on the DOAXBV row | Y | S |
| Previous or next hairstyle on the DOAXBV row | LT / RT | E / R |
| Move between pictures; hold to scroll | D-pad or left stick | Arrow keys |
| Previous or next group | LT / RT | E / R |
| Open or close Favorites in the browser | X | A |
| Mark or unmark a favorite in the browser | Y | S |
| Hide or show the browser list while browsing | LB | Q |
| Accept the highlighted outfit or suit, then confirm the costume | A | Z |
| Cancel browsing or back out of the costume list | B | X |

Accepting an accessory puts it on, or takes it off again, and keeps the list
open; what she wears is marked **(on)**. Accessories cannot be favorites.

Picking a swimsuit closes the list and leaves the **DOAXBV** row highlighted.
Confirm again to lock in your choice, or press **Up** or **Down** on that
row to return to the regular costumes. Picking any other outfit
in the browser jumps straight to that `COS.` row with
swimsuits cleared so you can confirm it normally. Modded outfits only appear
under their game when their importer manifest identifies
them; unlabelled mods are under **Other**. While you hold a direction the
fighter keeps her costume, and changes into the one you stop on. If you see **Check DOAXBV disc**,
check the disc path in the launcher and restart the game.

Press **F2** in the browser to search every group by name. **Enter** finishes typing
and **Esc** clears the search. While **DOAXBV** is active, the preview pulls
back to a full-body view so you can see the whole swimsuit. When only one
player has a costume list open, the browser docks in the opposite portrait box
so your fighter stays unobstructed; when both players browse at once, each
browser narrows to pages of six over the `COS.` tabs, and **LB** (**Q** on
keyboard) hides or restores the list while you keep scrolling.

The row uses the first available stock costume for hair. If that costume has
more than one hairstyle (Kasumi and Lei Fang), **LT / RT** on the row changes
it, and the suit is confirmed with the one you see. For the hair of another
costume, confirm that costume and put the swimsuit on in the fight. Tina, Lei Fang and
Christie keep that costume's bare DOA2U hands; the other girls use the suit's
own bare hands rather than its gloves, hand armor or wrist bands. DOA2U and
Remember Picks receive that stock costume. Confirming a normal costume clears
the swimsuit. Online selection keeps the game's own list; use the
[L3 menu](#online) there.

## In a fight

A confirmed costume takes priority over **Start In Favorite**. Fighters
without an explicit pick start in their DOA2U costume by default, or their
first saved favorite when that option is on.

Click **L3** (press in the left stick) on any controller to open the Swimsuits
menu, and again to close it. While the
menu is open, the controller's left half sets P1 and its right half P2, and a
panel shows both players' swimsuits.

| Menu open (**L3**) | P1 (left half) | P2 (right half) |
|---|---|---|
| Next / previous swimsuit | **LB** / **LT** | **RB** / **RT** |
| Mark or unmark a favorite | **X** | **B** |
| Browse only favorites, or every swimsuit again | **Y** | **Y** |
| Change swimsuits, headwear, glasses, wristwear or footwear | **D-pad up / down** | **D-pad up / down** |

On the keyboard these keys work as well:

| Keyboard | Effect |
|---|---|
| **1** / **2**, or **F5** / **F6** (hold **Shift** to go back) | P1 / P2 swimsuit |
| **F** (**Shift+F**: P2) | Mark the swimsuit as a favorite |
| **G** | Browse favorites only, or every swimsuit again |

Holding a switch scrolls. A box under the life bars shows each player's
swimsuit number and name while switching. The list for each fighter runs from
her DOA2U costume through every DOAXBV swimsuit she can wear.

Favorites are kept per girl in `private/suit-favorites.txt` and last between
sessions.

### Online

On DOA ONLINE, **L3** opens the same menu on Character Select, and **LB / LT**,
**RB / RT** or **1** dress your own fighter, whichever side you are on. For the
active fighters, **L3** is disabled during online fights (and closes
automatically when a fight starts) so an accidental stick click cannot interrupt
a match; spectators can still open it read-only. She keeps the suit for the next
fights until you leave DOA ONLINE.

Everyone in the room who has a DOAXBV disc set sees it, spectators too: the
games tell each other which suit and accessories are worn, never their files, and
each draws them from its own disc. A player without a disc sees the costume under
them, and one with an older version sees the suit without DOAXBV accessories. The
same goes for DOAX2 suits and accessories and an imported DOAX2 disc.
DOA TV viewers do not see the fighters' suits.

### In Free Camera

In [Free Camera and Photo Mode](free-camera.md), press **D-Pad Left** (without
**LB**) to select the next fighter, then hold **LB + D-Pad Left/Right** to
browse that selected fighter's suit; her suit name shows in the camera telemetry
bar. Turning the camera manually does not change the selected fighter. **L3**
cycles the camera speed there and does not open the Swimsuits menu.

## How it works

Online, `live_costumes.c` sends each player's suits to the room and puts the
others' on their fighters. Offline, `select_memory.cpp` wraps the game's costume list and its cycle
routine. `costume_select.cpp` handles browsing and sends a suit to the
renderer for the selected fighter and side. No new costume ID is stored in
the game or the save file.

The swimsuits are an engine-assisted host overlay. The runtime reads DOA2U's
live fighter slot state (`g_render_model`, each slot's XPR banks, its draw
lists, the physics root-bone tables and the bone matrix palette) and draws the
DOAXBV suit in place of the fighter's body, with **zero guest RAM writes**.
Nothing in the simulation changes, so the overlay is safe for rollback netplay
and SyncTest. It works on both the Direct3D 11 and the SDL_GPU (Vulkan,
Direct3D 12, Metal) backends.

DOAXBV keeps every suit as a separate file fitted to each girl's body; its
body and suit pieces, their textures and their vertex weights are all on the
disc. What the disc does not say is how the game puts them together: which
bone each piece hangs on, which body pieces a suit hides, and how the game
bends its CPU-skinned pieces each frame. Those were taken once, offline, and
reduced to a recipe per suit: bone bindings and offsets, materials, weld
lists for the joints, and for every piece where its bytes are on the disc and
the steps that turn them into the suit's. The pack stores identical pieces
once.

At run time the costume injector (`recomp-runtime/costume_inject.c`) loads a
suit when it is chosen: `costume_menu.c` manages the suit catalog, favorites
and overlay controls, `costume_asset.c` and `suit_recipe.c` read the ranges
the recipe names from the disc image or folder and parse its `DXC1` image
(composing cross-character exclusive suits onto the target girl's body via
`suit_refit.c`), `costume_pose.c` retargets DOAXBV's skeleton and simulates
physics, and the injector draws the suit over the fighter's body. Ankles, elbows, wrists and
toes bend each frame as DOAXBV bends them (`suit_joints.c`, with
`body_joints.c`); legs, skirts and tassels follow `suit_legs.c`,
`suit_skirt.c` and `suit_chain.c`. `costume_teams.c` keeps each girl's suit per
player team, so each Tag Battle partner keeps her own.

Suits build on a background thread with its own pack and disc handles, so
browsing does not stall: the fighter keeps what she wears until the new suit is
ready, and only the latest pick is built. A fight that starts first builds the
suit on the spot.

DOAX2 uses the same skeleton and draws a suit over a complete body: multi-body
suits hold a copy for each body shape, while single-shape character exclusives
are refitted onto the other fighters' bodies at load time via `suit_refit.c`.
`tools/costume_doax2.py` turns a body and a suit into the same `DXC1` image, and
the pack holds those images whole, storing shared pieces once.

`tools/costume_doax2_physics.py` adds what moves on a DOAX2 suit. Ribbons and
skirts are DOAXBV's chain and skirt records, big-endian and a little rearranged,
and the freest pieces are DOA4 `MULTI_CLOTH` meshes. The suit's draw list leaves
out what a chain or skirt moves, so the converter draws those meshes too.
Cords tied at both ends are the game's ropes (`game_fighter_rope.c`), stepped by
`recomp_suit_rope_step()`.
`costume_pose.c` steps the cloth with the solver DOA4 costumes use
(`multi_cloth_solve.c`), on a copy for each fighter that never touches the game's
memory, and `suit_refit.c` moves its rest shape and colliders to the body worn.

After a cut or a new suit, skirts, chains and cloth start over from a standing
pose and her legs rise under them in 6 steps, so a raised leg does not start on
the wrong side. The lowest point of her body is their floor.

The disc's colliders are only roughly her shape, so `costume_pose.c` then moves
each skirt or cloth vertex that is still inside her drawn body, or the underwear
on it, back out along the nearest surface. It leaves up to 7 mm between them, but
no more than the suit was modelled with, so seams and waistbands stay closed.
A skirt with a lining is two layers in one place, so each is drawn from its
front only.

An accessory is a rigid mesh on one bone with a placement for each girl.
The DOAX2 converter and `tools/doaxbv_accessories.py`, which writes DOAXBV's
recipes from its disc, move head pieces from that game's head to DOA2U's by the
eyes, and make hats a tenth larger to clear DOA2U's thicker hair. `costume_accessory.c`
keeps what each girl of each team wears, and the injector draws it once the
fighter's own draws are done, so lenses and veils blend over her face. Hats are
drawn 3 cm nearer the camera, which hides hair just outside them. Heels come
with the girl's own raised feet, drawn in place of the suit's flat ones, and her
drawn legs are 4 cm shorter so that she still stands on the floor.

A knockdown or throw takes her hat off once her latest hits cost 30 of her 300 life,
and her glasses at 45, as DOA2U does with its own costumes' items. They
tumble to the ground (`accessory_fall.c`), pass through the fighters, and stay
there until the next round. They are also back on when the life that hit cost is
back, as in Sparring or when a rewind online undoes it. In Tag Battle they are not
drawn while she is tagged out. All of it is drawing: each
player's game drops them by itself, so they may lie elsewhere on the other screen.

The fighter's own head, hair and eyes stay DOA2U's, so the overlay joins them
to the DOAXBV body at the neck. Tina, Lei Fang and Christie use DOA2U's live
animated hands, re-seated onto the DOAXBV wrist in bone-local space
(`costume_pose.c` / `costume_inject.c`). Kasumi, Helena, Ayane and Hitomi use
DOAXBV's bare hands driven directly by DOA2U's live `apv` hand poses (falling
back to DOAXBV's fist/flat morphs from `suit_hands.c` when a costume has no
compatible hand morph table, such as imported costumes), because their first
stock costume's hand meshes include gloves, hand armor or wrist bands. Set
`RECOMP_COSTUME_NATIVE_HANDS=0` to use DOAXBV's hands for every fighter, or `=1`
to force DOA2U's hands (including those stock pieces) for every fighter.

See [Sister-project reuse](reuse.md#doaxbv-swimsuits) for where this code comes
from.

## Limits

- Lisa is absent from DOA2U, so only six fighters (plus Christie when
  present) wear suits.
- Only chains that move a suit piece's vertices are read; DOAXBV's chains that
  draw rigid pieces at their nodes keep their rest shape.
- Past about 30 degrees the neck can crease slightly at the throat.
- Cloth highlights are a little strong under some stages' lights.
- DOAX2 suits do not move the chest, and their normal and highlight maps are not
  used. Ribbons on the head (CS-A, ON-M) go with DOAX2's head, which DOA2U's
  own replaces.
- Skirts can still clip a little on a fighter who sits or lies with her legs up.
- Loose bangles and DOAXBV's hanging ribbons do not swing, and long bangs or ribbons can still show through a
  hat.
- DOAXBV's 8 pendants are left out: the disc has no place for them on a girl.
  Seven of its animal ears are placed for one girl only, and fit the others as
  they fit her.

## Runtime options

| Variable | Effect |
|---|---|
| `RECOMP_DOAXBV_DISC` | The DOAXBV disc: an `.iso` or a folder with `datahdd.afs` and `datadvd.afs`. |
| `RECOMP_COSTUME_PACK` | The unpacked recipe pack. `tools/run_game.py` unpacks `recipes/doaxbv-suits.pack.gz` into `private/`. |
| `RECOMP_DOAX2_PACK` | The imported DOAX2 suits (`private/doax2-suits.pack`). |
| `RECOMP_DOAX2_ACCESSORIES` | The imported DOAX2 accessories (`private/doax2-accessories.pack`). |
| `RECOMP_DOAXBV_ACCESSORIES` | The unpacked DOAXBV accessory recipes (`private/doaxbv-accessories.pack`), used with `RECOMP_DOAXBV_DISC`. |
| `RECOMP_COSTUME_START_ACCESSORIES=<id>,...` | Test: every fighter starts in these accessories. An ID is 2000 (headwear), 2500 (glasses), 3000 (wristwear) or 3500 (footwear) plus the item's place on the disc, or for DOAXBV's plus 249 and the number in its name (_Headwear 12 (DOAXBV)_ is 2261). |
| `RECOMP_COSTUME_FAVORITES` | The favorites file. Default: `suit-favorites.txt` beside the recipe pack. |
| `RECOMP_COSTUME_START_FAVORITE=1` | Each fighter starts in her first favorite (the launcher's **Start In Favorite**). |
| `RECOMP_COSTUME_NATIVE_HANDS=0` | Uses DOAXBV's hands for every fighter. |
| `RECOMP_COSTUME_NATIVE_HANDS=1` | Forces DOA2U's hands (including first-costume gloves, armor and wrist bands) for every fighter. |
| `RECOMP_COSTUME_SKIN_MATCH=0` | Keeps DOAXBV's own skin colour. |
| `RECOMP_CHEST_PLACE=0` | Leaves the chest where DOAXBV's spine puts it. |
| `RECOMP_NECK_FOLLOW=0` | Skins the neck as DOAXBV does, without carrying it to the head. |
| `RECOMP_SKIRT_PHYSICS=0` | Leaves skirts and tassels in their captured shape. |
| `RECOMP_COSTUME_HEAD_UP`, `RECOMP_COSTUME_HEAD_FORWARD` | Override the girl's head offset, in cm. |
