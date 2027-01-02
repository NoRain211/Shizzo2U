/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "live_fight.h"

#include "game_guest_structs.h"
#include "game_state.h"
#include "kernel_abi.h"
#include "live_fight_rules.h"
#include "live_match_setup.h"
#include "live_session.h"
#include "runtime.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* A Live fight runs on rollback instead of the game's delay-based lockstep
   (docs/rollback-netcode.md, docs/xbox-live.md). Guest hooks carry it:

   - online_lockstep_frame 0x298930 (cdecl, 1 argument) hands the fight its
     pads from the lockstep ring. In a session the session's two pads are
     copied into the virtual pad slots instead, so both sides simulate the
     same inputs, and the batch counter advances one per frame, which is what
     the fight reseeds its Mersenne Twister from.
   - battle_online_round_start 0xd1000 (cdecl, returns 1 when aborted) runs
     once per match before its first round and waits for the peer's ready
     handshake. Letting it run keeps the game's session messages; the session
     starts on the first frame boundary after it returns, so both sides begin
     from the released state. Its last act (0xd1205) resumes the fight tasks,
     which step once before that boundary, so recomp_live_round_started
     clears the pads they read first.
     Survival (mode 6) and Team Battle (mode 8) with more than one member on
     either team (0x87ad3c, 0x87ad52) swap fighters mid-match, where only one
     side re-enters 0xd1000 while the other restarts lockstep in place
     (0xd1570 / 0xd2070); those fights keep the game's own lockstep from the
     start. A two-player Team Battle (1v1) keeps rollback.
     The title and menu demo scenes (their manager at 0x87f534) run real
     fights with up to four fighters and leave their poses in
     g_fighter_bone_matrices; a fight writes only the bones its own models
     have, so each side would start with what its last demo scene left. The
     four banks are zeroed here, before the session's first save. (The match
     load, battle_start_fight 0xce050, would be the natural place, but the
     program reaches it by a direct tail call that no lookup sees.)
     Other leftovers go with them, each of which made two sides with
     different histories fail the first check: g_cpu_ai_level 0x87d0d4, which
     an offline fight sets and a Live fight neither writes nor reads (the
     round's level update skips it while the player flag 0x8783a8 is 1); the
     KO replay's position, which every replay ends at 299; the hurtbox, body
     collision and attack hitbox buffers (0x877c74, 0x877cb8, 0x877f00,
     0x878310, 0x87a948, 0x87ad80, 0x87af5c, 0x87d108, 0x87d320, 0x87d408,
     0x87d4e0), whose unused slots keep earlier fights' values; the move
     startup window (0x87d238) and g_match_winner_side (0x87d23a, reset to 2);
     all four fighters' bone position banks (0x8783f0, 0x8793f0), since
     fighter_frame_update shifts pre-handshake cur -> prv on frame 0, plus
     fighters 2 and 3's second bone bank; g_side_has_two_human_pads (0x878398,
     2 bytes), which offline 4P Tag sets and Live never clears;
     g_team_battle_rosters (0x87ad3c, 44 bytes) outside Team Battle (or its
     unused places 1..6 plus the companion team lists in 1v1 Team Battle);
     frontend_selection_copy_to_side_setup's scratch copy (0x87d3d0, 28 bytes);
     the unused places of the per-side fighter and pick-costume lists
     (0x87ae0c, 0x87d24c, 0x87d3b8); and g_round_end_banner_id (0x87d492),
     which starts at 0x00 on a fresh boot until battle_round_end resets it to
     the 0xff no-banner sentinel.
   - battle_online_start_sync 0xd0cf0 (cdecl) runs first in battle_start_fight
     0xce050, before it loads either fighter; in a spectator it waits for the
     fight's header. Before it, the two fighters agree on what both load
     (live_match_setup.h). Doing that at the round start would be too late:
     battle_start_fight writes the side records back from the fighters it
     loaded, so by then a different costume byte is a different model.
   - online_lockstep_request_stop 0x293980 (cdecl) asks the game's lockstep to
     stop at the match end. In a session the request rides this side's next
     session pad and both sides reset the lockstep on that frame, so the stop
     lands on the same frame on both sides.
   - online_seed_random_from_session 0x127a00 seeds the fight RNG, which the
     rollback snapshots carry. The game's seed adds g_lockstep_batch, the
     number of lockstep batches this side happened to have exchanged when the
     scene reached the call. That matched on one machine, but across two peers
     the batches differ, the seeds differ, and every fight desynced at its
     first check. The hook seeds with the shared lockstep token and session
     key, and zeroes only the batch.
     game_mode_match_update 0xdb030 reseeds the same RNG every frame once the
     batch reaches 10, from the session key, the lockstep token,
     g_online_match_seq and the live batch. The game's lockstep start zeroes the
     batch, but its own exchanges run on until the round handshake returns, a
     count each side reaches separately, so the session zeroes it again where
     it starts (recomp_live_reset_lockstep_batch). The session's frames then
     add one each on both sides.
   - fighter_should_crouch_after_move 0x11810 (cdecl, 1 argument: side) checks
     the human input ring while g_match_side_setup[side] is non-zero, and
     otherwise falls through to a CPU branch that calls MSVC CRT _rand()
     (0x3352a4), whose per-thread LCG is never synced across peers. When a
     Live match is decided, battle_state_round_result clears both human flags
     before the winner finishes their final move; if that move ends with
     command 'I' (0x49), the winner hits the _rand() coin flip and crouches
     before their victory pose on one peer only. In an active Live session,
     return 0 instead of running the CPU _rand() fallback.
   - camera_pick_move_camera 0x376d0 (cdecl) picks aspect-specific scripts for
     17 Tag pair throws from bit 0 of g_video_mode_flags (0xe65a98). Clear
     bit 0 only across this call during an active Live session so 4:3 and 16:9
     peers keep the same camera side byte (0x87d49f).
   - sphere_in_view_cone 0x286790 (ECX = sphere) decides when a thrown item
     (0x53680, called from 0x53fb5) comes to rest: once it leaves the camera's
     view, which clears the "item is out" byte (0x850508 + slot) that lets the
     throw move start again. Both peers test the 4:3 view, for that call only.
   - ranking_write_match_result 0xd08e0 and ranking_write_character_stats_board
     0x297870 write the match's result. The match start (0xd07f0) already wrote
     it as lost and unfinished, so after a desync the first restores the record
     from before the match, instead of leaving that, and the second does nothing.

   - lockstep_set_requested_delay_batches 0x293a60 and
     lockstep_set_requested_batch_frames 0x293a90 (cdecl, 1 argument each)
     store the shape the host's next lockstep start (0x29c7b0) sends; the
     guest copies it. Every caller (0xd17fc, 0xd2145, 0xd25a8, and 0x2ab62a
     where the Live menu moves into a match) passes the delay the QoS round
     trip asks for, then 1 frame a batch. The game clamps the delay to 7
     frames, which it asks for from 167 ms and which carry a round trip to
     about 220 ms. Past that, frames stall on the other side's pad, and a
     stalled frame returns before it reads this side's pad, so presses are
     lost. The hooks store recomp_live_lockstep_shape's frames and batches
     instead, which differ from the game's only above 7 frames (201 ms).

   The pads' guest state: g_pad_state 0xa94a70 holds
   0x30-byte pads, slot 5 the local and slot 6 the remote fighter. */

enum {
    PAD_STATE = GUEST_PAD_STATE,
    PAD_BYTES = sizeof(GuestPad),
    LOCAL_PAD_SLOT = 5u,
    REMOTE_PAD_SLOT = 6u,
    LOCKSTEP_STALLED = 0x00f0a540u, /* g_lockstep_stalled */
    LOCKSTEP_BATCH = 0x00f0a560u,   /* g_lockstep_batch */
    LOCKSTEP_STATE = 0x00f191c8u,   /* 0 when no lockstep runs */
    LOCKSTEP_TOKEN = 0x00f09b88u,   /* the lockstep token */
    MSG10_STATE = 0x00f1ac04u,      /* g_msg10_state: 1 while this side sends a fight's records */
    SESSION_KEY = 0x00f21cdcu,      /* two words */
    ONLINE_MATCH_SEQ = 0x00f19a57u, /* g_online_match_seq */
    LOCKSTEP_RESET = 0x002936a0u,   /* online_lockstep_reset */
    MATCH_SIDE_SETUP = GUEST_FIELD_AT(GUEST_MATCH_SIDES, 0, GuestMatchSide, human),
    MATCH_SIDE_FIGHTER = GUEST_FIELD_AT(GUEST_MATCH_SIDES, 0, GuestMatchSide, character), /* then costume */
    MATCH_SIDE_BANK_SLOT = GUEST_FIELD_AT(GUEST_MATCH_SIDES, 0, GuestMatchSide, bank_slot),
    FIGHTER_STRIDE = sizeof(GuestMatchSide),
    VIDEO_MODE_FLAGS = 0x00e65a98u, /* g_video_mode_flags (bit 0 = widescreen) */
    BATTLE_GAME_MODE = GUEST_BATTLE_GAME_MODE,
    BATTLE_MODE_6 = 6u, /* brings fighters in through slots 2 and 3 (battle_team_member_enter_mode6) */
    BATTLE_MODE_TEAM = 8u,
    MATCH_CONTINUES = 0x008a3b00u, /* set as a Survival or Team Battle goes on to its next pair */
    GAME_TAG_MATCH = GUEST_GAME_TAG_MATCH,
    FIGHTER_BANK_LOADED = 0x0087ad74u, /* g_fighter_bank_loaded: one byte per fighter slot */
    FIGHTER_BANK_UNLOAD = 0x000d3ac0u, /* fighter_bank_unload (cdecl, 1 argument: the slot) */
    STACK_KEPT = 0x400u,               /* stack below ESP the unload call may write (it used 0x60) */
    TEAM_BATTLE_ROSTERS = 0x0087ad3cu, /* g_team_battle_rosters: 2 teams x 22 bytes */
    TEAM_BATTLE_ROSTER_STRIDE = 0x16u,
    TEAM_BATTLE_ROSTERS_BYTES = 0x2cu,
    TEAM_BATTLE_MAX_MEMBERS = 7u,
    TEAM_ACTIVE_CHARS = 0x0087ae0cu,    /* 2 teams x 7 bytes */
    TEAM_ACTIVE_COSTUMES = 0x0087d24cu, /* 2 teams x 7 bytes */
    TEAM_PICK_COSTUMES = 0x0087d3b8u,   /* 2 teams x 7 bytes */
    TEAM_SELECT_COPY = 0x0087d3d0u,     /* 2 teams x 7 x 2 bytes (frontend_selection_copy_to_side_setup scratch) */
    TEAM_SELECT_COPY_BYTES = 28u,
    MATCH_WINNER_SIDE = GUEST_MATCH_WINNER_SIDE,
    ROUND_END_BANNER = 0x0087d492u, /* g_round_end_banner_id: 0xff when no banner pending */
    LOCKSTEP_NEXT_DELAY = 0x00f0a734u,  /* the next start's delay in batches */
    LOCKSTEP_NEXT_FRAMES = 0x00f09a54u, /* the next start's frames per batch */
    FIGHTER_RENDER_OPTIONS = 0x008504ecu, /* g_fighter_render_options */
    ITEM_VIEW_TEST_RETURN = 0x00053fbau, /* after 0x53680's call to 0x286790 */
    VIEW_HALF_TAN_X = 0x00879bf4u, /* g_view_half_tan_x */
    VIEW_HALF_SIN_X = 0x00877c6cu, /* g_view_half_sin_x */
    VIEW_HALF_COS_X = 0x0087d228u, /* g_view_half_cos_x */
    VIEW_HALF_TAN_Y = 0x00877e9cu, /* g_view_half_tan_y: the same at every picture shape */
    LOCAL_PLAYER_SLOT = 0x00298f70u,   /* online_get_local_player_slot: -1 when watching */
    GRADE_FROM_POINTS = 0x002980b0u,   /* ranking_grade_from_points(points) */
    WRITE_GRADE_POINTS = 0x00297550u,  /* ranking_write_grade_points(points, grade) */
    WRITE_WIN_STREAK = 0x0029b380u,    /* ranking_write_win_streak(streak) */
    WRITE_BATTLE_TYPES = 0x00297700u,  /* ranking_write_all_battle_types(won, lost, unfinished) */
    BROADCAST_GRADE = 0x0029bde0u,     /* ranking_broadcast_grade */
    PROFILE_READ_START = 0x0029ba30u,  /* ranking_profile_page_read_start */
    ONLINE_MATCH_TYPE = 0x00f19a4fu,   /* types 2 and 3 keep no win streak */
    MATCH_START_POINTS = 0x008a3c9cu,  /* the player's points before the match (0xd07f0) */
    MATCH_START_STREAK = 0x008a3ae8u,  /* and their win streak */
};

/* Zeroed at each match's round start, before the session's first save. */
static const struct { uint32_t address, bytes; } leftovers[] = {
    {0x00875c20u, 4u * 0x800u}, /* g_fighter_bone_matrices: 4 fighters, 32 bones */
    {0x00877c74u, 8u * 4u},     /* body collision capsule radii: 2 fighters, 4 slots */
    {0x00877cb8u, 30u * 0x10u}, /* attack hitbox positions: 2 fighters, 15 slots */
    {0x00877f00u, 32u * 0x20u}, /* capsule hurtbox ends: 2 fighters, 16 slots */
    {0x00878310u, 32u * 4u},    /* sphere hurtbox radii */
    {0x00878398u, 2u},          /* g_side_has_two_human_pads: offline 4P Tag only */
    {0x008783f0u, 4u * 0x400u}, /* all 4 fighters' bone positions, this frame and last */
    {0x008793f0u, 4u * 0x200u}, /* all 4 fighters' bone positions */
    {0x0087a948u, 32u * 0x10u}, /* sphere hurtbox centres */
    {0x0087ad80u, 32u * 4u},    /* capsule hurtbox radii */
    {0x0087ae2cu, 2u},          /* the KO replay's frame */
    {0x0087af5cu, 8u * 4u},     /* body collision sphere radii: 2 fighters, 4 slots */
    {0x0087bfa0u, 2u * 0x800u}, /* fighters 2 and 3's second bone bank */
    {0x0087d0d4u, 1u},          /* g_cpu_ai_level */
    {0x0087d108u, 8u * 0x20u},  /* body collision capsule endpoints: 2 fighters, 4 slots */
    {0x0087d238u, 4u},          /* startup window (0x87d238), g_match_winner_side (set to 2 below), pad */
    {0x0087d25cu, 4u},          /* the KO replay's position */
    {0x0087d320u, 30u * 2u},    /* g_fighter_attack_hitbox_slots: 2 fighters, 15 slots */
    {TEAM_SELECT_COPY, TEAM_SELECT_COPY_BYTES}, /* frontend_selection_copy_to_side_setup scratch */
    {0x0087d408u, 30u * 4u},    /* attack hitbox radii: 2 fighters, 15 slots */
    {0x0087d4e0u, 8u * 0x10u},  /* body collision sphere centres: 2 fighters, 4 slots */
};

/* The program's own bodies, which every hook falls back to. */
extern void sub_00298930(void); /* online_lockstep_frame */
extern void sub_000D1000(void); /* battle_online_round_start */
extern void sub_000D0CF0(void); /* battle_online_start_sync */
extern void sub_00293980(void); /* online_lockstep_request_stop */
extern void sub_00127A00(void); /* online_seed_random_from_session */
extern void sub_00011810(void); /* fighter_should_crouch_after_move */
extern void sub_000376D0(void); /* camera_pick_move_camera */
extern void sub_00286790(void); /* sphere_in_view_cone */
extern void sub_000D08E0(void); /* ranking_write_match_result */
extern void sub_00297870(void); /* ranking_write_character_stats_board */
extern void sub_00294C90(void); /* online_msg10_load_ring_record */
extern void sub_00295250(void); /* online_msg10_stream_end */
extern void sub_00295720(void); /* online_msg10_stream_end_match */

/* DOA TV publisher hooks (live_tv.c). Weak fallbacks keep live_fight_test standalone. */
void recomp_live_tv_on_msg10_record(const uint8_t *record, uint32_t record_size);
void recomp_live_tv_on_msg10_end(void);
#if defined(_MSC_VER)
#if defined(_M_IX86)
#pragma comment(linker, "/alternatename:_recomp_live_tv_on_msg10_record=_recomp_live_tv_on_msg10_record_unbound")
#pragma comment(linker, "/alternatename:_recomp_live_tv_on_msg10_end=_recomp_live_tv_on_msg10_end_unbound")
#else
#pragma comment(linker, "/alternatename:recomp_live_tv_on_msg10_record=recomp_live_tv_on_msg10_record_unbound")
#pragma comment(linker, "/alternatename:recomp_live_tv_on_msg10_end=recomp_live_tv_on_msg10_end_unbound")
#endif
void recomp_live_tv_on_msg10_record_unbound(const uint8_t *record, uint32_t record_size)
{
    (void)record;
    (void)record_size;
}
void recomp_live_tv_on_msg10_end_unbound(void) {}
#else
__attribute__((weak)) void recomp_live_tv_on_msg10_record(const uint8_t *record, uint32_t record_size)
{
    (void)record;
    (void)record_size;
}
__attribute__((weak)) void recomp_live_tv_on_msg10_end(void) {}
#endif

/* Audited pure-draw passes skipped on hidden rollback rerun frames
   (recomp_live_skip_hidden_draw): zero game RNG (mt19937), zero kept[]
   writes, exact RET N stack cleanup verified against /DOA2.xbe. 0x288aa0
   and 0x288e40 skip in game_render_draw.c; 0x000b0600 skips in
   game_hud_text.c.
   fighter_draw_secondary (0x5b9c0) is intentionally NOT skipped so secondary
   draws still step fighter_accessory_item_update (0x53680) through
   live_fighter_render_task while skipping mesh/attachment submission.
   Some skipped bodies do call CRT _rand (0x3352a4): draw_stage_twinkle_points
   directly, and fighter_draw (0x5b490, via 0x60d40) under the mirror and
   shadow passes. Its LCG at ptd+0x14 is snapshotted guest RAM, so a skip
   leaves it at a different value after a hidden rerun. That is safe only while
   no gameplay path reads _rand in a Live session: the one known reader, the
   0x11810 CPU crouch fallback, is hooked above, and _rand is time-seeded per
   peer, so it never matched across peers. */
#define RECOMP_HIDDEN_DRAW_SKIP(hex, ret_bytes) \
    extern void sub_##hex(void); \
    static void skip_##hex(void) \
    { \
        if (!recomp_live_skip_hidden_draw()) { \
            sub_##hex(); \
            return; \
        } \
        recomp_runtime.registers.esp += 4u + (ret_bytes); \
    }

/* Core 3D model draw family (remaining 8 of 10). */
RECOMP_HIDDEN_DRAW_SKIP(00288C00, 0u)  /* model_draw_flags (RET) */
RECOMP_HIDDEN_DRAW_SKIP(002890F0, 4u)  /* model_draw_faded_nocull (RET 4) */
RECOMP_HIDDEN_DRAW_SKIP(00288540, 8u)  /* model_draw_instances_random_alpha (RET 8) */
RECOMP_HIDDEN_DRAW_SKIP(00288690, 8u)  /* model_draw_instances_alpha (RET 8) */
RECOMP_HIDDEN_DRAW_SKIP(002883D0, 8u)  /* RET 8 */
RECOMP_HIDDEN_DRAW_SKIP(002880F0, 8u)  /* RET 8 */
RECOMP_HIDDEN_DRAW_SKIP(002887D0, 8u)  /* RET 8 */
RECOMP_HIDDEN_DRAW_SKIP(00288200, 12u) /* RET 0xc */

/* Offscreen mirror, shadow-map, bloom and distortion passes (11 functions). */
RECOMP_HIDDEN_DRAW_SKIP(00278720, 0u)  /* stage_shadow_map_render (RET) */
RECOMP_HIDDEN_DRAW_SKIP(0026D3E0, 0u)  /* water_mirror_render (RET) */
RECOMP_HIDDEN_DRAW_SKIP(002811E0, 0u)  /* plane_mirror_render (RET) */
RECOMP_HIDDEN_DRAW_SKIP(001FAAF0, 0u)  /* RET */
RECOMP_HIDDEN_DRAW_SKIP(00193A10, 0u)  /* RET */
RECOMP_HIDDEN_DRAW_SKIP(001EE9C0, 0u)  /* RET */
RECOMP_HIDDEN_DRAW_SKIP(001AF520, 0u)  /* RET */
RECOMP_HIDDEN_DRAW_SKIP(00276830, 0u)  /* bloom_apply_back_buffer (RET) */
RECOMP_HIDDEN_DRAW_SKIP(002768A0, 0u)  /* bloom_apply_glow_source (RET) */
RECOMP_HIDDEN_DRAW_SKIP(0027BE10, 8u)  /* RET 8 */
RECOMP_HIDDEN_DRAW_SKIP(0027C400, 4u)  /* RET 4 */

/* Fighter mesh list and attachment skinning/draw (cdecl RET). */
RECOMP_HIDDEN_DRAW_SKIP(0005AEF0, 0u)  /* fighter_mesh_draw_list */
RECOMP_HIDDEN_DRAW_SKIP(00063940, 0u)  /* bone_skin_matrix_build */
RECOMP_HIDDEN_DRAW_SKIP(00063840, 0u)  /* fighter_attachments_draw */

/* Lens flare visibility test (cdecl RET). */
RECOMP_HIDDEN_DRAW_SKIP(00276D40, 0u)  /* flare_poll_and_start_visibility_test */

/* Stage snowfall and point-sprite draws (cdecl RET). */
RECOMP_HIDDEN_DRAW_SKIP(001A54A0, 0u)  /* white_storm_snowfall_draw */
RECOMP_HIDDEN_DRAW_SKIP(001ED3A0, 0u)  /* koku_an_snowfall_draw */
RECOMP_HIDDEN_DRAW_SKIP(002660A0, 0u)  /* stage_points_draw */
RECOMP_HIDDEN_DRAW_SKIP(0025AEE0, 0u)  /* draw_stage_twinkle_points */

/* Stage-object draw primitives below 0x288000, called directly from stage
   updates and effects. Void; they write only the render state at
   0xea6660-0xea6720, D3D state copies at 0x355xxx, and per-frame queue
   blocks, all of which render_reset_frame_queues and render_reset_d3d_state
   rebuild each frame. No matrix stack writes. */
RECOMP_HIDDEN_DRAW_SKIP(002878B0, 4u)  /* model_draw_ex (RET 4) */
RECOMP_HIDDEN_DRAW_SKIP(00287B20, 4u)  /* model_queue_draw_alpha (RET 4) */
RECOMP_HIDDEN_DRAW_SKIP(00287C20, 0u)  /* model_draw_strips_immediate (RET) */
RECOMP_HIDDEN_DRAW_SKIP(00287DD0, 4u)  /* model_draw_instances (RET 4) */
RECOMP_HIDDEN_DRAW_SKIP(00287F10, 8u)  /* model_draw_instances_flags (RET 8) */

/* Stage effect passes (RET). water_draw and stage_effect_bump_draw touch only
   their own constant-initialised statics (water_draw also renormalises its
   private water plane normal at 0xe5b418-0xe5b420) and D3D state;
   stage_draw_point_sprites and stage25_draw_uv_scroll_layers bracket their
   matrix work in a push/pop pair. */
RECOMP_HIDDEN_DRAW_SKIP(0026C980, 0u)  /* water_draw */
RECOMP_HIDDEN_DRAW_SKIP(002807F0, 0u)  /* stage_effect_bump_draw */
RECOMP_HIDDEN_DRAW_SKIP(00234420, 0u)  /* stage_draw_point_sprites */
RECOMP_HIDDEN_DRAW_SKIP(001AA820, 0u)  /* stage25_draw_uv_scroll_layers */

#undef RECOMP_HIDDEN_DRAW_SKIP

/* True only inside sub_0005A740 when live_fighter_render_task itself set bit 15
   (0x8000) in param_3; never live across a frame boundary. */
static bool hidden_nodraw_added;

/* A fighter's cloth, hair, ribbons, ropes and cloth grids: one record per
   physics slot, which only the cloth code (0x4b000-0x5ae00) reads. Each family
   is a count byte in the head and a table of entries, whose moving nodes lie in
   the record's node pool. */
enum {
    PHYSICS_RECORDS = 0x0080b7a8u,
    PHYSICS_STRIDE = 0xf994u,
    PHYSICS_SLOTS = 4u,
    PHYSICS_POOL = 0x2f18u,     /* the node pool, from here... */
    PHYSICS_POOL_END = 0xf958u, /* ...to here */
    PHYSICS_POOL_BYTES = PHYSICS_POOL_END - PHYSICS_POOL,
    PHYSICS_NODE = 0x40u,
    /* Head byte 0's reset bits for the families below. Bit 2 (accessories) moves
       the fight, and bit 4 belongs to a family that is not skipped. */
    PHYSICS_RESET_BITS = 0x01u | 0x02u | 0x20u,
};

static const struct { uint8_t count; uint16_t table, stride, nodes, most; } cloth_families[] = {
    {0x02u, 0x0010u, 0x68u, 0x48u, 80u}, /* strands (0x591a0) */
    {0x03u, 0x2090u, 0x7cu, 0x70u, 8u},  /* cloth strands (0x51f20) */
    {0x08u, 0x2938u, 0x0cu, 0x08u, 16u}, /* ribbons (0x59970) */
    {0x09u, 0x29f8u, 0xa0u, 0x9cu, 2u},  /* ropes (0x59c90) */
    {0x0au, 0x2b38u, 0x7cu, 0x70u, 8u},  /* grids (0x57550) */
};
enum { CLOTH_FAMILIES = sizeof cloth_families / sizeof cloth_families[0], CLOTH_BLOCKS = 80u + 8u + 16u + 2u + 8u };

typedef struct ClothBlock { uint32_t offset, size; } ClothBlock; /* in the node pool */

/* The nodes as the last shown frame left them. */
static struct {
    uint8_t reset;  /* reset bits seen on hidden frames, for the next shown one */
    bool rewound;   /* hidden frames ran since, so guest RAM holds older nodes */
    uint32_t count;
    ClothBlock blocks[CLOTH_BLOCKS];
    uint8_t nodes[PHYSICS_POOL_BYTES];
} held_cloth[PHYSICS_SLOTS];

static uint32_t cloth_node_count(uint32_t family, const uint8_t *entry)
{
    switch (family) {
    case 1u: return entry[5] * (entry[6] + 1u); /* the roots, then a row per substep */
    case 2u: return entry[0] | (uint32_t)entry[1] << 8;
    case 4u: return entry[5] * (uint32_t)entry[6];
    default: return entry[0];
    }
}

static uint32_t cloth_blocks(uint32_t record, ClothBlock *blocks)
{
    uint32_t count = 0u;
    for (uint32_t f = 0u; f < CLOTH_FAMILIES; ++f) {
        const uint32_t used = *recomp_memory(record + cloth_families[f].count, 1u);
        for (uint32_t i = 0u; i < used && i < cloth_families[f].most; ++i) {
            const uint8_t *entry = recomp_memory(
                record + cloth_families[f].table + i * cloth_families[f].stride, cloth_families[f].stride);
            uint32_t nodes;
            memcpy(&nodes, entry + cloth_families[f].nodes, sizeof nodes);
            const uint32_t offset = nodes - (record + PHYSICS_POOL);
            const uint32_t size = cloth_node_count(f, entry) * PHYSICS_NODE;
            if (offset < PHYSICS_POOL_BYTES && size <= PHYSICS_POOL_BYTES - offset)
                blocks[count++] = (ClothBlock){offset, size};
        }
    }
    return count;
}

/* fighter_render_task (0x5a740, cdecl RET): on hidden frames, set bit 15
   (0x8000) in param_3 (esp + 12) so mesh skinning skips.
   live_accessory_item_update clears that hook-added bit around 0x53680 so
   thrown-item pose writeback (0x53ffb-0x54047) runs while model_draw (0x288aa0)
   still skips. Caller stack is restored.

   Only draws read the cloth, so it moves once per shown frame, from where the
   last shown frame left it: hidden frames run with the families' counts at zero,
   and the next shown frame first puts back the nodes a rewind undid. */
extern void sub_0005A740(void);
static void live_fighter_render_task(void)
{
    const uint32_t slot = *recomp_memory(recomp_runtime.registers.esp + 8u, 1u); /* param_2 */
    const uint32_t record = PHYSICS_RECORDS + slot * PHYSICS_STRIDE;
    if (!recomp_live_skip_hidden_draw()) {
        if (slot >= PHYSICS_SLOTS || (!held_cloth[slot].rewound && !recomp_live_skips_hidden_draws())) {
            sub_0005A740();
            return;
        }
        ClothBlock blocks[CLOTH_BLOCKS];
        uint8_t *const pool = recomp_memory(record + PHYSICS_POOL, PHYSICS_POOL_BYTES);
        uint32_t count = cloth_blocks(record, blocks);
        /* Another costume's nodes stay where its load put them. */
        if (held_cloth[slot].rewound && count == held_cloth[slot].count &&
            memcmp(blocks, held_cloth[slot].blocks, count * sizeof *blocks) == 0) {
            for (uint32_t i = 0u; i < count; ++i)
                memcpy(pool + blocks[i].offset, held_cloth[slot].nodes + blocks[i].offset, blocks[i].size);
        }
        *recomp_memory(record, 1u) |= held_cloth[slot].reset;
        held_cloth[slot].reset = 0u;
        held_cloth[slot].rewound = false;
        sub_0005A740();
        count = cloth_blocks(record, blocks);
        for (uint32_t i = 0u; i < count; ++i)
            memcpy(held_cloth[slot].nodes + blocks[i].offset, pool + blocks[i].offset, blocks[i].size);
        memcpy(held_cloth[slot].blocks, blocks, count * sizeof *blocks);
        held_cloth[slot].count = count;
        return;
    }
    const uint32_t options_arg = recomp_runtime.registers.esp + 12u;
    uint32_t *const options = recomp_memory_u32(options_arg);
    const uint32_t saved = *options;
    const bool prev = hidden_nodraw_added;
    uint8_t counts[CLOTH_FAMILIES] = {0};
    if (slot < PHYSICS_SLOTS) {
        /* The task clears the reset bits once it has seen them. */
        held_cloth[slot].reset |= *recomp_memory(record, 1u) & PHYSICS_RESET_BITS;
        held_cloth[slot].rewound = true;
        for (uint32_t f = 0u; f < CLOTH_FAMILIES; ++f) {
            uint8_t *const used = recomp_memory(record + cloth_families[f].count, 1u);
            counts[f] = *used;
            *used = 0u;
        }
    }
    hidden_nodraw_added = (saved & 0x8000u) == 0u;
    *options = saved | 0x8000u;
    sub_0005A740();
    hidden_nodraw_added = prev;
    *recomp_memory_u32(options_arg) = saved;
    for (uint32_t f = 0u; slot < PHYSICS_SLOTS && f < CLOTH_FAMILIES; ++f)
        *recomp_memory(record + cloth_families[f].count, 1u) = counts[f];
}

extern void sub_00053680(void); /* fighter_accessory_item_update */
/* fighter_accessory_item_update (0x53680, cdecl RET): bit 15 of
   g_fighter_render_options skips the item's rotation/translation writeback at
   0x53ffb-0x54047 as well as model_draw (0x288aa0). Clear the bit when
   live_fighter_render_task added it so the item moves identically on hidden
   frames while model_draw suppresses drawing; keep a caller-supplied 0x8000
   (fighter_draw's warmup loop). */
static RecompFunction accessory_item_body = sub_00053680; /* or the decompiled body */

void recomp_live_set_accessory_item_body(RecompFunction body)
{
    accessory_item_body = body != NULL ? body : sub_00053680;
}

static void live_accessory_item_update(void)
{
    if (!hidden_nodraw_added) {
        accessory_item_body();
        return;
    }
    uint32_t *const options = recomp_memory_u32(FIGHTER_RENDER_OPTIONS);
    const uint32_t saved = *options;
    *options = saved & ~0x8000u;
    accessory_item_body();
    *recomp_memory_u32(FIGHTER_RENDER_OPTIONS) = saved;
}

/* fighter_stencil_shadow_draw_hook (0x632e0, cdecl RET): consumes the pending
   flag at 0x854de0 and skips the stencil shadow passes. */
extern void sub_000632E0(void);
static void live_fighter_stencil_shadow_draw(void)
{
    if (!recomp_live_skip_hidden_draw()) {
        sub_000632E0();
        return;
    }
    *recomp_memory(0x00854de0u, 1u) = 0u;
    recomp_runtime.registers.esp += 4u;
}

/* Both sides, at the start of the session frame whose pads carry the stop. */
void recomp_live_stop_lockstep(void)
{
    /* The reset also puts the next start's shape back to 3 batches of 1
       frame, which the game's own stop (0x298b9d) leaves alone. Only the
       menu transition (0x2ab5b0) and Tag and Team Battle swaps set it again,
       so a lockstep started before either would run at 3 at any round trip. */
    const uint32_t delay = *recomp_memory_u32(LOCKSTEP_NEXT_DELAY);
    const uint32_t frames = *recomp_memory_u32(LOCKSTEP_NEXT_FRAMES);
    kernel_call_guest(LOCKSTEP_RESET, NULL, 0u);
    *recomp_memory_u32(LOCKSTEP_NEXT_DELAY) = delay;
    *recomp_memory_u32(LOCKSTEP_NEXT_FRAMES) = frames;
}

void recomp_live_reset_lockstep_batch(void)
{
    *recomp_memory_u32(LOCKSTEP_BATCH) = 0u;
}

RecompLiveSeedInputs recomp_live_seed_inputs(void)
{
    RecompLiveSeedInputs in;
    in.key0 = *recomp_memory_u32(SESSION_KEY);
    in.key1 = *recomp_memory_u32(SESSION_KEY + 4u);
    in.token = *recomp_memory_u32(LOCKSTEP_TOKEN);
    in.batch = *recomp_memory_u32(LOCKSTEP_BATCH);
    memcpy(&in.match_seq, recomp_memory(ONLINE_MATCH_SEQ, 4u), 4u); /* unaligned */
    in.setup = recomp_live_match_setup_hash();
    return in;
}

/* A Single match and a two-player Team Battle (1v1) use each side's active bank
   slot (0x87ae51, 0x87aee5) and leave the side's other slot (active ^ 2) idle.
   The active slot is the side or side | 2: a Single match's load (0xcb3e0 ->
   0xd4fe0) puts a fighter no slot holds yet in active ^ 2 and moves the side
   there, so slots 2 and 3 are not idle by number. A bank still loaded in an
   idle slot (from spectating, an earlier Tag match, or an earlier fighter) is
   on that side only: the game unloads idle slots just where it wants their
   memory (0xaadd0 in the lobby, 0xc5d40 for the stage), and 0xc5080 runs
   0x5aeb0 on every flagged slot (0x87ad74[4]). Unload each idle flagged slot as
   0xc5d40 does, and not the slot's model (0xd3fa0), which this fight may use
   (live_fight_rules.c). A slot whose flag is clear may hold the stage, and is
   left alone. Only one side makes the call, so it leaves no trace: the fight
   reads leftover stack words into state the peers compare. */
static void unload_fighter_bank_slot(uint32_t slot)
{
    if (slot >= 4u || *recomp_memory(FIGHTER_BANK_LOADED + slot, 1u) == 0u) return;
    const RecompRegisters registers = recomp_runtime.registers;
    uint8_t below[STACK_KEPT];
    uint8_t *stack = recomp_memory(registers.esp - STACK_KEPT, STACK_KEPT);
    memcpy(below, stack, STACK_KEPT);
    kernel_call_guest(FIGHTER_BANK_UNLOAD, &slot, 1u);
    memcpy(stack, below, STACK_KEPT);
    recomp_runtime.registers = registers;
    fprintf(stderr, "recomp live: unloaded the fighter bank left in slot %u\n", slot);
}

static void unload_idle_partner_banks(void)
{
    const uint8_t mode = *recomp_memory(BATTLE_GAME_MODE, 1u);
    if (*recomp_memory(GAME_TAG_MATCH, 1u) != 0u || mode == BATTLE_MODE_6) return;
    const uint32_t active0 = *recomp_memory(MATCH_SIDE_BANK_SLOT, 1u);
    const uint32_t active1 = *recomp_memory(MATCH_SIDE_BANK_SLOT + FIGHTER_STRIDE, 1u);
    if (active0 < 4u && (active0 ^ 2u) != active1) unload_fighter_bank_slot(active0 ^ 2u);
    if (active1 < 4u && (active1 ^ 2u) != active0) unload_fighter_bank_slot(active1 ^ 2u);
}

/* In a two-player Team Battle, select_setup_new_match_online copies each
   console's own initial pick into unused team places 1..6, and
   frontend_selection_copy_to_side_setup copies all 7 entries into the active
   lists. Zero every place past each team's count (0x87d3d0 is cleared in
   leftovers[] for all rollback modes), and give place 0 the fighter the side
   loaded: battle_start_fight wrote it to place active >> 1, as below. */
static void clear_unused_team_slots(void)
{
    for (uint32_t team = 0u; team < 2u; ++team) {
        const uint32_t roster = TEAM_BATTLE_ROSTERS + team * TEAM_BATTLE_ROSTER_STRIDE;
        uint32_t count = *recomp_memory(roster, 1u);
        if (count > TEAM_BATTLE_MAX_MEMBERS) count = TEAM_BATTLE_MAX_MEMBERS;
        const uint32_t unused = TEAM_BATTLE_MAX_MEMBERS - count;
        if (unused == 0u) continue;
        memset(recomp_memory(roster + 1u + count, unused), 0, unused);
        memset(recomp_memory(roster + 8u + count, unused), 0, unused);
        memset(recomp_memory(roster + 15u + count, unused), 0, unused);
        memset(recomp_memory(TEAM_ACTIVE_CHARS + team * TEAM_BATTLE_MAX_MEMBERS + count, unused), 0, unused);
        memset(recomp_memory(TEAM_ACTIVE_COSTUMES + team * TEAM_BATTLE_MAX_MEMBERS + count, unused), 0, unused);
        memset(recomp_memory(TEAM_PICK_COSTUMES + team * TEAM_BATTLE_MAX_MEMBERS + count, unused), 0, unused);
        const uint8_t *fighter = recomp_memory(MATCH_SIDE_FIGHTER + team * FIGHTER_STRIDE, 2u);
        *recomp_memory(roster + 1u, 1u) = *recomp_memory(TEAM_ACTIVE_CHARS + team * TEAM_BATTLE_MAX_MEMBERS, 1u) = fighter[0];
        *recomp_memory(roster + 8u, 1u) = *recomp_memory(TEAM_ACTIVE_COSTUMES + team * TEAM_BATTLE_MAX_MEMBERS, 1u) =
            *recomp_memory(TEAM_PICK_COSTUMES + team * TEAM_BATTLE_MAX_MEMBERS, 1u) = fighter[1];
    }
}

/* battle_start_fight (0xce254) writes a side's fighter to place active >> 1 of
   its lists, so in a Single match the written place follows each runner's bank
   slot and the other keeps an old value. The fight can read either place: e.g.
   0x10d850 checks the other place for character 4 during character 8's move
   0x11b. Put the side's own fighter in both and clear the rest: both sides loaded
   the agreed one (live_match_setup.h), so this spreads no local pick. Keep slot
   0 of g_player_pick_costumes (0x87d3b8) synced to this side's costume and
   clear unused places 1..6, which select_setup_previous_picks_online leaves
   behind. A Tag match keeps its partners in places 0 and 1
   (normalize_tag_fighter_lists). */
static void normalize_single_fighter_lists(void)
{
    for (uint32_t side = 0u; side < 2u; ++side) {
        const uint8_t *fighter = recomp_memory(MATCH_SIDE_FIGHTER + side * FIGHTER_STRIDE, 2u);
        uint8_t *chars = recomp_memory(TEAM_ACTIVE_CHARS + side * TEAM_BATTLE_MAX_MEMBERS, TEAM_BATTLE_MAX_MEMBERS);
        uint8_t *costumes = recomp_memory(TEAM_ACTIVE_COSTUMES + side * TEAM_BATTLE_MAX_MEMBERS, TEAM_BATTLE_MAX_MEMBERS);
        uint8_t *picks = recomp_memory(TEAM_PICK_COSTUMES + side * TEAM_BATTLE_MAX_MEMBERS, TEAM_BATTLE_MAX_MEMBERS);
        memset(chars, 0, TEAM_BATTLE_MAX_MEMBERS);
        memset(costumes, 0, TEAM_BATTLE_MAX_MEMBERS);
        memset(picks, 0, TEAM_BATTLE_MAX_MEMBERS);
        chars[0] = chars[1] = fighter[0];
        costumes[0] = costumes[1] = fighter[1];
        picks[0] = fighter[1];
    }
}

/* A Tag match's fighters and partners are places 0 and 1 of the lists; an
   earlier Team Battle, Story or demo can leave the rest, and the pick costumes
   are only where Character Select left them. */
static void normalize_tag_fighter_lists(void)
{
    enum { PARTNERS = 2u, UNUSED = TEAM_BATTLE_MAX_MEMBERS - PARTNERS };
    for (uint32_t side = 0u; side < 2u; ++side) {
        const uint32_t at = side * TEAM_BATTLE_MAX_MEMBERS;
        memset(recomp_memory(TEAM_ACTIVE_CHARS + at + PARTNERS, UNUSED), 0, UNUSED);
        memset(recomp_memory(TEAM_ACTIVE_COSTUMES + at + PARTNERS, UNUSED), 0, UNUSED);
        memcpy(recomp_memory(TEAM_PICK_COSTUMES + at, TEAM_BATTLE_MAX_MEMBERS),
            recomp_memory(TEAM_ACTIVE_COSTUMES + at, TEAM_BATTLE_MAX_MEMBERS), TEAM_BATTLE_MAX_MEMBERS);
    }
}

/* Survival (mode 6) and multi-member Team Battle (mode 8 with >1 member on
   either team) swap fighters mid-match; only one side re-enters 0xd1000 at
   a swap while the other restarts lockstep in place (0xd1570 / 0xd2070),
   so those fights stay on the game's own lockstep from the start. Their
   members can be more than the two players a setup exchange speaks for. */
static bool fight_changes_fighters(void)
{
    const uint8_t mode = *recomp_memory(BATTLE_GAME_MODE, 1u);
    return mode == BATTLE_MODE_6 || (mode == BATTLE_MODE_TEAM &&
        (*recomp_memory(TEAM_BATTLE_ROSTERS, 1u) > 1u ||
            *recomp_memory(TEAM_BATTLE_ROSTERS + TEAM_BATTLE_ROSTER_STRIDE, 1u) > 1u));
}

static void live_start_fight_online(void)
{
    if (!fight_changes_fighters() && *recomp_memory(MATCH_CONTINUES, 1u) == 0u) recomp_live_match_setup_agree();
    sub_000D0CF0();
}

static void live_lockstep_frame(void)
{
    if (!recomp_live_rollback_active()) {
        sub_00298930();
        return;
    }
    /* The active guest port (g_frontend_active_pad, usually 0) is this console's own
       controller and the other port (1 when active is 0, else 0) is the opponent's, on both
       sides (recomp_netplay_session_pad), so the pause menu stays local. The fight reads the
       virtual slots, local first, on every player index. */
    const uint32_t local_port = recomp_game_active_pad();
    const uint32_t remote_port = local_port == 0u ? 1u : 0u;
    memcpy(recomp_memory(PAD_STATE + LOCAL_PAD_SLOT * PAD_BYTES, PAD_BYTES),
        recomp_memory(PAD_STATE + local_port * PAD_BYTES, PAD_BYTES), PAD_BYTES);
    memcpy(recomp_memory(PAD_STATE + REMOTE_PAD_SLOT * PAD_BYTES, PAD_BYTES),
        recomp_memory(PAD_STATE + remote_port * PAD_BYTES, PAD_BYTES), PAD_BYTES);
    *recomp_memory_u32(LOCKSTEP_STALLED) = 0u;
    ++*recomp_memory_u32(LOCKSTEP_BATCH);
    kernel_return_caller_cleanup(0u);
}

static void live_lockstep_set_delay(void)
{
    uint32_t frames, delay;
    recomp_live_lockstep_shape((int32_t)kernel_arg(1u), &frames, &delay);
    *recomp_memory_u32(LOCKSTEP_NEXT_DELAY) = delay;
    *recomp_memory_u32(LOCKSTEP_NEXT_FRAMES) = frames;
    kernel_return_caller_cleanup(delay);
}

/* Every caller passes 1 right after the delay, which set the frames. */
static void live_lockstep_set_batch_frames(void)
{
    kernel_return_caller_cleanup(*recomp_memory_u32(LOCKSTEP_NEXT_FRAMES));
}

static void live_round_start(void)
{
    uint32_t local = 0u, opponent = 0u;
    sub_000D1000();
    /* Aborted (the peer left or the handshake failed): there is no fight to
       roll back, so leave the game to its own session messages. */
    if (recomp_runtime.registers.eax != 0u) return;
    recomp_live_match_started();
    /* Survival (mode 6) and multi-member Team Battle (mode 8 with >1 member on
       either team) swap fighters mid-match; only one side re-enters 0xd1000 at
       a swap while the other restarts lockstep in place (0xd1570 / 0xd2070),
       so keep those fights on the game's own lockstep from the start. */
    const uint8_t mode = *recomp_memory(BATTLE_GAME_MODE, 1u);
    if (fight_changes_fighters()) {
        fprintf(stderr, "recomp live: battle mode %u (%u vs %u) can change fighters; "
            "the game keeps its own lockstep\n", mode, *recomp_memory(TEAM_BATTLE_ROSTERS, 1u),
            *recomp_memory(TEAM_BATTLE_ROSTERS + TEAM_BATTLE_ROSTER_STRIDE, 1u));
        return;
    }
    for (size_t i = 0u; i < sizeof leftovers / sizeof *leftovers; ++i)
        memset(recomp_memory(leftovers[i].address, leftovers[i].bytes), 0, leftovers[i].bytes);
    *recomp_memory(MATCH_WINNER_SIDE, 1u) = 2u;
    if (mode != BATTLE_MODE_TEAM) {
        memset(recomp_memory(TEAM_BATTLE_ROSTERS, TEAM_BATTLE_ROSTERS_BYTES), 0, TEAM_BATTLE_ROSTERS_BYTES);
        if (*recomp_memory(GAME_TAG_MATCH, 1u) == 0u) normalize_single_fighter_lists();
        else normalize_tag_fighter_lists();
    } else {
        clear_unused_team_slots();
    }
    *recomp_memory(ROUND_END_BANNER, 1u) = 0xffu;
    unload_idle_partner_banks();
    if (recomp_game_live_fight_pair(&local, &opponent)) recomp_live_round_started(opponent);
    else
        fprintf(stderr, "recomp live: the session names no lockstep fighter pair; "
            "the game keeps its own lockstep\n");
}

static void live_request_stop(void)
{
    if (!recomp_live_rollback_active()) {
        sub_00293980();
        return;
    }
    recomp_live_request_stop();
    kernel_return_caller_cleanup(0u);
}

void recomp_live_send_lockstep_stop(void)
{
    kernel_call_guest(0x00293980u, NULL, 0u);
}

/* The game's seed is the lockstep token plus the session key plus
   g_lockstep_batch. The token and key are shared by both peers, but the batch
   is how many exchanges this side had run when the scene reached the call; it
   need not match the other peer's. Zero it for the call so the seed uses only
   the shared values, then put the exchange's count back. */
static void live_seed_random(void)
{
    uint32_t *batch = recomp_memory_u32(LOCKSTEP_BATCH);
    const uint32_t saved = *batch;
    *batch = 0u;
    sub_00127A00();
    *batch = saved;
}

/* Both peers run this fight: under rollback, or on the game's own lockstep (Survival and
   larger Team Battles, or a fight whose session ended). */
static bool synced_fight(void)
{
    return recomp_live_rollback_active() || *recomp_memory_u32(LOCKSTEP_STATE) != 0u;
}

/* camera_pick_move_camera (0x376d0, cdecl): 17 Tag pair throws have separate
   4:3 and 16:9 camera scripts (table 0x637908) chosen by bit 0 of
   g_video_mode_flags (0xe65a98). Different scripts can leave the camera side
   byte (0x87d49f) opposite across a 4:3 and 16:9 peer, mirroring later stick
   inputs. Clear bit 0 only around this pick during a Live session so both
   peers choose the 4:3 script, then restore it. */
static void live_camera_pick_move_camera(void)
{
    if (!synced_fight()) {
        sub_000376D0();
        return;
    }
    uint32_t *const flags = recomp_memory_u32(VIDEO_MODE_FLAGS);
    const uint32_t saved = *flags;
    *flags = saved & ~1u;
    sub_000376D0();
    *recomp_memory_u32(VIDEO_MODE_FLAGS) = saved;
}

static RecompFunction view_test_body = sub_00286790; /* or the decompiled body */

void recomp_live_set_view_test_body(RecompFunction body)
{
    view_test_body = body != NULL ? body : sub_00286790;
}

/* The cone's height is the same at every picture shape, so the 4:3 width comes from it.
   Drawing keeps this PC's own cone. */
static void live_sphere_in_view_cone(void)
{
    if (*recomp_memory_u32(recomp_runtime.registers.esp) != ITEM_VIEW_TEST_RETURN || !synced_fight()) {
        view_test_body();
        return;
    }
    static const uint32_t addresses[3] = {VIEW_HALF_TAN_X, VIEW_HALF_SIN_X, VIEW_HALF_COS_X};
    float saved[3], tan_y;
    memcpy(&tan_y, recomp_memory(VIEW_HALF_TAN_Y, sizeof tan_y), sizeof tan_y);
    const float tan_x = tan_y * (4.0f / 3.0f);
    const float squared = tan_x * tan_x;
    const float cos_x = 1.0f / sqrtf(1.0f + squared);
    const float shared[3] = {tan_x, tan_x * cos_x, cos_x};
    for (unsigned i = 0u; i < 3u; ++i) {
        uint8_t *const value = recomp_memory(addresses[i], sizeof(float));
        memcpy(&saved[i], value, sizeof(float));
        memcpy(value, &shared[i], sizeof(float));
    }
    view_test_body();
    for (unsigned i = 0u; i < 3u; ++i) memcpy(recomp_memory(addresses[i], sizeof(float)), &saved[i], sizeof(float));
}

static uint32_t call_guest(uint32_t address, const uint32_t *arguments, unsigned count)
{
    kernel_call_guest(address, arguments, count);
    return recomp_runtime.registers.eax;
}

/* ranking_write_match_result (0xd08e0, cdecl, no arguments). The boards hold running totals,
   so a write left out here would still count the match at the next one. */
static void live_write_match_result(void)
{
    if (!recomp_live_match_voided()) {
        recomp_live_match_result_written();
        sub_000D08E0();
        return;
    }
    if (call_guest(LOCAL_PLAYER_SLOT, NULL, 0u) != UINT32_MAX) {
        const uint32_t points = *recomp_memory_u32(MATCH_START_POINTS);
        const uint32_t grade = call_guest(GRADE_FROM_POINTS, &points, 1u);
        call_guest(WRITE_GRADE_POINTS, (const uint32_t[]){points, grade}, 2u);
        const uint8_t type = *recomp_memory(ONLINE_MATCH_TYPE, 1u);
        if (type != 2u && type != 3u) call_guest(WRITE_WIN_STREAK, recomp_memory_u32(MATCH_START_STREAK), 1u);
        call_guest(WRITE_BATTLE_TYPES, (const uint32_t[]){0u, 0u, UINT32_MAX}, 3u);
        call_guest(BROADCAST_GRADE, NULL, 0u);
        call_guest(PROFILE_READ_START, NULL, 0u);
        fprintf(stderr, "recomp live: the match desynced; the rankings keep the record from before it\n");
    }
    kernel_return_caller_cleanup(0u);
}

/* ranking_write_character_stats_board (0x297870, cdecl, 2 arguments). */
static void live_write_character_stats(void)
{
    if (recomp_live_match_voided()) kernel_return_caller_cleanup(0u);
    else sub_00297870();
}

static void live_should_crouch_after_move(void)
{
    if (synced_fight()) {
        const uint32_t side = kernel_arg(1u);
        if (side < 2u && *recomp_memory(MATCH_SIDE_SETUP + side * FIGHTER_STRIDE, 1u) == 0u) {
            kernel_return_caller_cleanup(0u);
            return;
        }
    }
    sub_00011810();
}

/* DOA TV on-demand msg10 capture: online_msg10_load_ring_record (cdecl) fills
   the complete msg10 state record built every 5 frames by FUN_00295390. Capture
   those exact bytes right after the fill and upload when watched. */
static void live_msg10_load_ring_record(void)
{
    const uint32_t record_addr = kernel_arg(1u);
    sub_00294C90();
    if (record_addr != 0u) {
        const uint32_t size = *recomp_memory_u32(record_addr + 0x14u);
        if (size >= 0x18u && size <= 0x200u)
            recomp_live_tv_on_msg10_record(recomp_memory(record_addr, size), size);
    }
}

/* The game sends its END only for a stream it was sending (g_msg10_state 1);
   it also calls these with no stream, as at a fight's start. */
static void live_msg10_end_a(void)
{
    const bool sending = *recomp_memory_u32(MSG10_STATE) == 1u;
    sub_00295250();
    if (sending) recomp_live_tv_on_msg10_end();
}

static void live_msg10_end_b(void)
{
    const bool sending = *recomp_memory_u32(MSG10_STATE) == 1u;
    sub_00295720();
    if (sending) recomp_live_tv_on_msg10_end();
}

RecompFunction recomp_live_fight_lookup(uint32_t guest_address)
{
    if (recomp_netplay_session_live()) {
        switch (guest_address) {
        case 0x00298930u: return live_lockstep_frame;
        case 0x000d0cf0u: return live_start_fight_online;
        case 0x000d1000u: return live_round_start;
        case 0x00293980u: return live_request_stop;
        case 0x00293a60u: return live_lockstep_set_delay;
        case 0x00293a90u: return live_lockstep_set_batch_frames;
        case 0x00127a00u: return live_seed_random;
        case 0x00011810u: return live_should_crouch_after_move;
        case 0x000376d0u: return live_camera_pick_move_camera;
        case 0x00286790u: return live_sphere_in_view_cone;
        case 0x000d08e0u: return live_write_match_result;
        case 0x00297870u: return live_write_character_stats;
        case 0x00294c90u: return live_msg10_load_ring_record;
        case 0x00295250u: return live_msg10_end_a;
        case 0x00295720u: return live_msg10_end_b;
        default: break;
        }
    }
    if (!recomp_netplay_session_enabled()) return NULL;
    switch (guest_address) {
    /* Core 3D model draw family (0x288aa0 and 0x288e40 skip in game_render_draw.c). */
    case 0x00288c00u: return skip_00288C00;
    case 0x002890f0u: return skip_002890F0;
    case 0x00288540u: return skip_00288540;
    case 0x00288690u: return skip_00288690;
    case 0x002883d0u: return skip_002883D0;
    case 0x002880f0u: return skip_002880F0;
    case 0x002887d0u: return skip_002887D0;
    case 0x00288200u: return skip_00288200;
    /* Offscreen mirror, shadow-map, bloom and distortion passes. */
    case 0x00278720u: return skip_00278720;
    case 0x0026d3e0u: return skip_0026D3E0;
    case 0x002811e0u: return skip_002811E0;
    case 0x001faaf0u: return skip_001FAAF0;
    case 0x00193a10u: return skip_00193A10;
    case 0x001ee9c0u: return skip_001EE9C0;
    case 0x001af520u: return skip_001AF520;
    case 0x00276830u: return skip_00276830;
    case 0x002768a0u: return skip_002768A0;
    case 0x0027be10u: return skip_0027BE10;
    case 0x0027c400u: return skip_0027C400;
    /* Fighter render task (keep simulation, set bit 15 skip-draw; clear bit 15
       around accessory item update so thrown-item pose writeback runs). */
    case 0x0005a740u: return live_fighter_render_task;
    case 0x00053680u: return live_accessory_item_update;
    /* Fighter mesh list, attachment skinning and stencil shadows. */
    case 0x0005aef0u: return skip_0005AEF0;
    case 0x00063940u: return skip_00063940;
    case 0x00063840u: return skip_00063840;
    case 0x000632e0u: return live_fighter_stencil_shadow_draw;
    /* Lens flare visibility test. */
    case 0x00276d40u: return skip_00276D40;
    /* Stage snowfall and point-sprite draws. */
    case 0x001a54a0u: return skip_001A54A0;
    case 0x001ed3a0u: return skip_001ED3A0;
    case 0x002660a0u: return skip_002660A0;
    case 0x0025aee0u: return skip_0025AEE0;
    /* Stage-object draw primitives. */
    case 0x002878b0u: return skip_002878B0;
    case 0x00287b20u: return skip_00287B20;
    case 0x00287c20u: return skip_00287C20;
    case 0x00287dd0u: return skip_00287DD0;
    case 0x00287f10u: return skip_00287F10;
    /* Stage effect passes. */
    case 0x0026c980u: return skip_0026C980;
    case 0x002807f0u: return skip_002807F0;
    case 0x00234420u: return skip_00234420;
    case 0x001aa820u: return skip_001AA820;
    default: return NULL;
    }
}
