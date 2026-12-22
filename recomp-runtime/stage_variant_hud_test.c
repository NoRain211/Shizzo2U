/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "stage_variant_hud.h"
#include "overlay_text.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void expect(const char *what, int ok)
{
    if (!ok) {
        fprintf(stderr, "FAIL stage variant hud: %s\n", what);
        ++failures;
    }
}

/* Minimal stubs for input_host_win32.h and stage_select.h so this test runs
   deterministically without SDL3 or guest RAM. */
static RecompInputPromptMode stub_prompt_mode = RECOMP_INPUT_PROMPT_XBOX;
static int stub_kb_bound[RECOMP_INPUT_BIND_COUNT];
static RecompStageVariantHook installed_hook;

RecompInputPromptMode recomp_input_host_prompt_mode(void)
{
    return stub_prompt_mode;
}

int recomp_input_host_bound(unsigned binding, bool pad)
{
    (void)pad;
    return binding < RECOMP_INPUT_BIND_COUNT ? stub_kb_bound[binding] : -1;
}

const char *recomp_input_host_source_label(bool pad, int source)
{
    (void)pad;
    switch (source) {
    case 0x26: return "Up";
    case 0x28: return "Down";
    case 'W': return "W";
    case 'S': return "S";
    case 'E': return "E";
    case 'Q': return "Q";
    case 'Z': return "Z";
    case 'X': return "X";
    default: return NULL;
    }
}

void recomp_stage_select_set_variant_hook(RecompStageVariantHook hook)
{
    installed_hook = hook;
}

static void test_format_all_variants(void)
{
    const RecompStageVariantInputPrompt xb = {RECOMP_INPUT_PROMPT_XBOX, NULL, NULL};
    const RecompStageVariantInputPrompt ps = {RECOMP_INPUT_PROMPT_PLAYSTATION, NULL, NULL};
    RecompOverlayStageVariant out;

    /* Invalid / inapplicable inputs clear output and return false. */
    RecompStageVariantState none = {RECOMP_STAGE_VARIANT_NONE, 0u, 0u, 0xffu, false, false};
    expect("null state hides", !recomp_stage_variant_hud_format(NULL, &xb, &out) && !out.visible);
    expect("none kind hides", !recomp_stage_variant_hud_format(&none, &xb, &out) && !out.visible);
    RecompStageVariantState bad_idx = {RECOMP_STAGE_VARIANT_AERIAL_GARDENS, 2u, 2u, 15u, false, false};
    expect("out-of-range index hides", !recomp_stage_variant_hud_format(&bad_idx, &xb, &out) && !out.visible);

    /* White Storm: 4 verified variants. */
    const struct { uint8_t idx; uint8_t icon; const char *label; } ws[4] = {
        {0u, RECOMP_STAGE_ICON_CLEAR, "Clear"},
        {1u, RECOMP_STAGE_ICON_SNOW, "Snowing"},
        {2u, RECOMP_STAGE_ICON_SNOWMAN, "Snowman"},
        {3u, RECOMP_STAGE_ICON_SNOW_SNOWMAN, "Snowing + Snowman"},
    };
    for (unsigned i = 0u; i < 4u; ++i) {
        RecompStageVariantState s = {RECOMP_STAGE_VARIANT_WHITE_STORM, ws[i].idx, 4u, 0u, false, false};
        expect("white storm variant formats",
            recomp_stage_variant_hud_format(&s, &xb, &out) && out.visible && !out.confirming &&
            out.index == ws[i].idx && out.count == 4u && out.icon == ws[i].icon &&
            out.input_style == RECOMP_OVERLAY_INPUT_XBOX &&
            strcmp(out.label, ws[i].label) == 0 &&
            strcmp(out.key_up, "Up") == 0 && strcmp(out.key_down, "Down") == 0);
    }

    /* Aerial Gardens: Day / Night (PlayStation prompt style). */
    RecompStageVariantState ag = {RECOMP_STAGE_VARIANT_AERIAL_GARDENS, 1u, 2u, 1u, false, false};
    expect("aerial night PS prompt",
        recomp_stage_variant_hud_format(&ag, &ps, &out) && out.visible &&
        out.icon == RECOMP_STAGE_ICON_NIGHT && strcmp(out.label, "Night") == 0 &&
        out.input_style == RECOMP_OVERLAY_INPUT_PLAYSTATION &&
        strcmp(out.key_up, "Up") == 0 && strcmp(out.key_down, "Down") == 0);

    /* Great Opera: On Fire / Calm. */
    RecompStageVariantState op0 = {RECOMP_STAGE_VARIANT_GREAT_OPERA, 0u, 2u, 10u, false, false};
    RecompStageVariantState op1 = {RECOMP_STAGE_VARIANT_GREAT_OPERA, 1u, 2u, 11u, false, false};
    expect("opera on fire",
        recomp_stage_variant_hud_format(&op0, &xb, &out) &&
        out.icon == RECOMP_STAGE_ICON_FIRE && strcmp(out.label, "On Fire") == 0);
    expect("opera calm",
        recomp_stage_variant_hud_format(&op1, &xb, &out) &&
        out.icon == RECOMP_STAGE_ICON_CALM && strcmp(out.label, "Calm") == 0);

    /* Miyama: honest Variant 1..4 labels (offline and online). */
    RecompStageVariantState mi = {RECOMP_STAGE_VARIANT_MIYAMA, 2u, 4u, 63u, true, false};
    expect("miyama variant 3 online",
        recomp_stage_variant_hud_format(&mi, &xb, &out) && out.visible &&
        out.icon == RECOMP_STAGE_ICON_VARIANT && strcmp(out.label, "Variant 3") == 0 &&
        out.index == 2u && out.count == 4u);

    /* Confirming state keeps variant label but strips interactive prompts. */
    mi.confirming = true;
    expect("confirming hides interactive prompt",
        recomp_stage_variant_hud_format(&mi, &xb, &out) && out.visible && out.confirming &&
        strcmp(out.label, "Variant 3") == 0 && out.key_up[0] == '\0' && out.key_down[0] == '\0');
}

static void test_keyboard_bindings_and_shadowing(void)
{
    for (unsigned i = 0u; i < RECOMP_INPUT_BIND_COUNT; ++i) stub_kb_bound[i] = -1;
    stub_kb_bound[RECOMP_INPUT_BIND_UP] = 'W';
    stub_kb_bound[RECOMP_INPUT_BIND_DOWN] = 'S';
    stub_prompt_mode = RECOMP_INPUT_PROMPT_KEYBOARD;

    recomp_overlay_hud_set_hidden(false);
    recomp_stage_variant_hud_install(true);
    expect("hook registered", installed_hook != NULL);

    RecompStageVariantState s = {RECOMP_STAGE_VARIANT_WHITE_STORM, 1u, 4u, 0u, false, false};
    installed_hook(&s);
    RecompOverlayHudSnapshot snap;
    expect("rebound keyboard W/S shown",
        recomp_overlay_hud_take_all(&snap) && snap.stage_variant.visible &&
        snap.stage_variant.input_style == RECOMP_OVERLAY_INPUT_KEYBOARD &&
        strcmp(snap.stage_variant.key_up, "W") == 0 &&
        strcmp(snap.stage_variant.key_down, "S") == 0);

    /* Unbound Up collapses Down cleanly into key_up. */
    stub_kb_bound[RECOMP_INPUT_BIND_UP] = -1;
    installed_hook(&s);
    expect("unbound Up collapses Down cleanly",
        recomp_overlay_hud_take_all(&snap) && snap.stage_variant.visible &&
        strcmp(snap.stage_variant.key_up, "S") == 0 &&
        snap.stage_variant.key_down[0] == '\0');

    /* Both unbound omits keycaps only while keeping variant badge. */
    stub_kb_bound[RECOMP_INPUT_BIND_DOWN] = -1;
    installed_hook(&s);
    expect("both unbound omits keycaps only",
        recomp_overlay_hud_take_all(&snap) && snap.stage_variant.visible &&
        strcmp(snap.stage_variant.label, "Snowing") == 0 &&
        snap.stage_variant.key_up[0] == '\0' && snap.stage_variant.key_down[0] == '\0');

    /* Frame-based auto-clear: survives 2 missed frames, clears on 3rd. */
    recomp_stage_variant_hud_on_frame(); /* consumes seen_this_frame */
    expect("still visible after active frame", recomp_overlay_hud_take_all(&snap) && snap.stage_variant.visible);
    recomp_stage_variant_hud_on_frame(); /* missed 1 */
    expect("survives 1 missed frame", recomp_overlay_hud_take_all(&snap) && snap.stage_variant.visible);
    recomp_stage_variant_hud_on_frame(); /* missed 2 */
    expect("survives 2 missed frames", recomp_overlay_hud_take_all(&snap) && snap.stage_variant.visible);
    recomp_stage_variant_hud_on_frame(); /* missed 3 -> cleared */
    expect("clears after 3 missed frames", !recomp_overlay_hud_take_all(&snap) && !snap.stage_variant.visible);

    /* Explicit NULL from hook clears immediately (e.g. moving to Random). */
    installed_hook(&s);
    expect("re-published", recomp_overlay_hud_take_all(&snap) && snap.stage_variant.visible);
    installed_hook(NULL);
    expect("NULL clears immediately", !recomp_overlay_hud_take_all(&snap) && !snap.stage_variant.visible);

    recomp_stage_variant_hud_install(false);
    expect("uninstall removes hook", installed_hook == NULL);
}

static void test_random_hint_pill(void)
{
    RecompOverlayRandomHint out;
    expect("hidden clears output", !recomp_select_random_hud_format(false, RECOMP_INPUT_PROMPT_XBOX, NULL, &out) &&
        !out.visible && out.key[0] == '\0');
    expect("xbox LT", recomp_select_random_hud_format(true, RECOMP_INPUT_PROMPT_XBOX, NULL, &out) &&
        out.visible && out.input_style == RECOMP_OVERLAY_INPUT_XBOX && strcmp(out.key, "LT") == 0);
    expect("playstation L2", recomp_select_random_hud_format(true, RECOMP_INPUT_PROMPT_PLAYSTATION, NULL, &out) &&
        out.visible && out.input_style == RECOMP_OVERLAY_INPUT_PLAYSTATION && strcmp(out.key, "L2") == 0);
    expect("keyboard E", recomp_select_random_hud_format(true, RECOMP_INPUT_PROMPT_KEYBOARD, "E", &out) &&
        out.visible && out.input_style == RECOMP_OVERLAY_INPUT_KEYBOARD && strcmp(out.key, "E") == 0);
    expect("empty keyboard hides", !recomp_select_random_hud_format(true, RECOMP_INPUT_PROMPT_KEYBOARD, "", &out) &&
        !out.visible);

    for (unsigned i = 0u; i < RECOMP_INPUT_BIND_COUNT; ++i) stub_kb_bound[i] = -1;
    stub_kb_bound[RECOMP_INPUT_BIND_LTRIG] = 'E';
    stub_prompt_mode = RECOMP_INPUT_PROMPT_KEYBOARD;

    recomp_stage_variant_hud_install(true);

    RecompOverlayHudSnapshot snap;
    recomp_stage_variant_hud_on_random_hint(true);
    expect("keyboard E published",
        recomp_overlay_hud_take_all(&snap) && snap.random_hint.visible &&
        snap.random_hint.input_style == RECOMP_OVERLAY_INPUT_KEYBOARD &&
        strcmp(snap.random_hint.key, "E") == 0);

    stub_kb_bound[RECOMP_INPUT_BIND_LTRIG] = 'Q';
    recomp_stage_variant_hud_on_random_hint(true);
    expect("rebound keyboard Q shown",
        recomp_overlay_hud_take_all(&snap) && snap.random_hint.visible &&
        strcmp(snap.random_hint.key, "Q") == 0);

    stub_kb_bound[RECOMP_INPUT_BIND_LTRIG] = -1;
    recomp_stage_variant_hud_on_random_hint(true);
    expect("unbound keyboard key suppresses random hint",
        !recomp_overlay_hud_take_all(&snap) && !snap.random_hint.visible);

    stub_kb_bound[RECOMP_INPUT_BIND_LTRIG] = 'E';
    recomp_stage_variant_hud_on_random_hint(true);
    recomp_stage_variant_hud_on_frame();
    expect("survives active frame", recomp_overlay_hud_take_all(&snap) && snap.random_hint.visible);
    recomp_stage_variant_hud_on_frame();
    recomp_stage_variant_hud_on_frame();
    expect("survives 2 missed frames", recomp_overlay_hud_take_all(&snap) && snap.random_hint.visible);
    recomp_stage_variant_hud_on_frame();
    expect("clears on 3rd missed frame", !recomp_overlay_hud_take_all(&snap) && !snap.random_hint.visible);

    recomp_stage_variant_hud_on_random_hint(true);
    recomp_stage_variant_hud_on_random_hint(false);
    expect("false clears immediately", !recomp_overlay_hud_take_all(&snap) && !snap.random_hint.visible);

    recomp_stage_variant_hud_install(false);
}

int main(void)
{
    test_format_all_variants();
    test_keyboard_bindings_and_shadowing();
    test_random_hint_pill();
    return failures == 0 ? 0 : 1;
}
