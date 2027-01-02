/* suit_chain.c on a made-up tassel and cord: four links from a root on a still
   bone hang straight down at their lengths; a capsule where the tassel
   hangs pushes it out; the node frames are the identity rotation when the
   chain hangs straight. */
#include "suit_chain.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

int main(void)
{
    static RecompSuitChainShape shape;
    shape.bone = 0; shape.nodes = 4; shape.length = 0.03f;
    shape.gravity = 0.02f; shape.inertia = 0.8f; shape.damping = 0.3f; shape.decay = 0.4f;
    shape.root[0] = 0.05f; shape.root[1] = 0.0f; shape.root[2] = 0.1f;
    float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, bones[32][16], frame[RECOMP_SUIT_CHAIN_NODES][16];
    for (unsigned i = 0; i < 32u; ++i) memcpy(bones[i], identity, sizeof identity);

    static RecompSuitChain c;
    recomp_suit_chain_reset(&c, &shape, identity, (const float (*)[16])bones, -1e9f);
    for (unsigned t = 0; t < 200u; ++t) recomp_suit_chain_step(&c, &shape, identity, (const float (*)[16])bones, -1e9f);
    for (unsigned i = 0; i < 4u; ++i) {
        const float *l = c.node[i].link;
        CHECK(fabsf(sqrtf(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]) - 0.03f) < 1e-4f);
        CHECK(l[1] < -0.0299f);
    }
    recomp_suit_chain_frames(&c, &shape, identity, frame);
    CHECK(fabsf(frame[3][0] - 1.0f) < 1e-3f && fabsf(frame[3][5] - 1.0f) < 1e-3f && fabsf(frame[3][10] - 1.0f) < 1e-3f);
    CHECK(fabsf(frame[3][13] + 0.12f) < 1e-3f);

    /* A vertical capsule (axis y, centre x 0.05 z 0.08, radius 0.04) round the hanging tassel. */
    shape.collider_count = 1;
    shape.collider[0] = (RecompSuitSkirtCollider){0, 3, {1.0f, 0.05f, 0.08f, 0.04f, -0.2f, -0.02f}};
    for (unsigned t = 0; t < 60u; ++t) recomp_suit_chain_step(&c, &shape, identity, (const float (*)[16])bones, -1e9f);
    recomp_suit_chain_frames(&c, &shape, identity, frame);
    const float dx = frame[3][12] - 0.05f, dz = frame[3][14] - 0.08f;
    CHECK(sqrtf(dx * dx + dz * dz) > 0.039f);

    /* A capsule along x lists its centre as z, then y: it holds the tassel off in front. */
    shape.collider[0] = (RecompSuitSkirtCollider){0, 3, {0.0f, 0.08f, -0.12f, 0.04f, -0.2f, 0.2f}};
    for (unsigned t = 0; t < 60u; ++t) recomp_suit_chain_step(&c, &shape, identity, (const float (*)[16])bones, -1e9f);
    recomp_suit_chain_frames(&c, &shape, identity, frame);
    CHECK(hypotf(frame[3][13] + 0.12f, frame[3][14] - 0.08f) > 0.039f);

    /* So does an ellipsoid. */
    shape.collider[0] = (RecompSuitSkirtCollider){0, 5, {0.05f, -0.12f, 0.08f, 0.05f, 0.05f, 0.04f}};
    for (unsigned t = 0; t < 60u; ++t) recomp_suit_chain_step(&c, &shape, identity, (const float (*)[16])bones, -1e9f);
    recomp_suit_chain_frames(&c, &shape, identity, frame);
    const float ex = (frame[3][12] - 0.05f) / 0.05f, ey = (frame[3][13] + 0.12f) / 0.05f, ez = (frame[3][14] - 0.08f) / 0.04f;
    CHECK(ex * ex + ey * ey + ez * ez > 0.97f);

    /* A box moves a point out through its nearest face. */
    const RecompSuitSkirtCollider box = {0, 2, {-0.2f, 0.2f, -0.1f, 0.1f, -0.05f, 0.17f}};
    const float in[3] = {0.0f, 0.0f, 0.15f}, out[3] = {0.0f, 0.0f, 0.18f};
    float push[3];
    CHECK(recomp_suit_clear_shape(&box, in, in, push) && push[0] == 0.0f && push[1] == 0.0f && fabsf(push[2] - 0.02f) < 1e-6f);
    CHECK(!recomp_suit_clear_shape(&box, out, out, push));

    /* A rope of 11 links of 3 cm between points 20 cm apart sags evenly and stays tied at both. */
    static RecompSuitChainShape cord;
    cord.nodes = 11; cord.length = 0.03f; cord.gravity = 0.005f; cord.damping = 0.8f; cord.decay = 0.3f;
    cord.root[0] = -0.1f;
    const RecompSuitRope rope = {.bone = 5, .end = {0.1f, 0.0f, 0.0f}};
    static RecompSuitChain r;
    for (unsigned t = 0; t < 100u; ++t) {
        for (unsigned b = 0; b < 32u; ++b) bones[b][12] = 0.01f * (float)t; /* she walks */
        recomp_suit_rope_step(&r, &cord, &rope, bones[0], (const float (*)[16])bones, -1e9f, 0.4f);
        recomp_suit_chain_frames(&r, &cord, bones[0], frame);
        CHECK(hypotf(hypotf(frame[10][12] - 0.1f, frame[10][13]), frame[10][14]) < 1e-4f);
        for (unsigned i = 0; i < 11u; ++i) {
            const float *l = r.node[i].link;
            CHECK(sqrtf(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]) < (i ? 0.0301f : 0.04f)); /* the pull up from the end is last */
        }
    }
    CHECK(frame[4][13] < -0.08f && fabsf(frame[4][13] - frame[5][13]) < 0.02f);

    /* The floor holds it up. */
    for (unsigned t = 0; t < 60u; ++t)
        recomp_suit_rope_step(&r, &cord, &rope, bones[0], (const float (*)[16])bones, -0.05f, 0.4f);
    for (unsigned i = 0; i < 10u; ++i) CHECK(r.node[i].parent[1] > -0.0471f);

    /* So it does under a body that reaches into it; the rope slips out beside the body unless it is dead centre. */
    cord.nodes = 2; cord.length = 0.3f;
    cord.collider_count = 1u;
    for (unsigned b = 0; b < 32u; ++b) bones[b][12] = 0.0f;
    for (unsigned i = 0; i < 2u; ++i) {
        const float z = i ? 0.005f : 0.0f, *at = r.node[0].parent;
        cord.collider[0] = (RecompSuitSkirtCollider){0, 4, {0.0f, 0.0f, z, 0.06f}};
        memset(&r, 0, sizeof r);
        for (unsigned t = 0; t < 100u; ++t)
            recomp_suit_rope_step(&r, &cord, &rope, bones[0], (const float (*)[16])bones, -0.05f, 0.4f);
        CHECK(at[1] > -0.0471f);
        CHECK(i == 0u || hypotf(hypotf(at[0], at[1]), at[2] - z) > 0.055f);
    }

    if (failures) return 1;
    puts("suit chain: ok");
    return 0;
}
