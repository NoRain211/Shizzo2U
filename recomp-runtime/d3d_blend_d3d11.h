// SPDX-License-Identifier: GPL-3.0-or-later
/* The Direct3D 11 presenter's blend conversions, included inside its anonymous
   namespace to keep it under public-export.json's size limit. */
#ifndef DOA2U_RECOMP_D3D_BLEND_D3D11_H
#define DOA2U_RECOMP_D3D_BLEND_D3D11_H

D3D11_BLEND hostBlendFactor(RecompD3dBlendFactor factor, bool alpha_channel)
{
    switch (factor) {
    case RECOMP_D3D_BLEND_ZERO:
        return D3D11_BLEND_ZERO;
    case RECOMP_D3D_BLEND_CONSTANT_COLOR:
    case RECOMP_D3D_BLEND_CONSTANT_ALPHA:
        return D3D11_BLEND_BLEND_FACTOR;
    case RECOMP_D3D_BLEND_INV_CONSTANT_COLOR:
    case RECOMP_D3D_BLEND_INV_CONSTANT_ALPHA:
        return D3D11_BLEND_INV_BLEND_FACTOR;
    case RECOMP_D3D_BLEND_SRC_COLOR:
        /* The alpha blend equation may only name alpha operands. */
        return alpha_channel ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case RECOMP_D3D_BLEND_INV_SRC_COLOR:
        return alpha_channel ? D3D11_BLEND_INV_SRC_ALPHA
                             : D3D11_BLEND_INV_SRC_COLOR;
    case RECOMP_D3D_BLEND_SRC_ALPHA:
        return D3D11_BLEND_SRC_ALPHA;
    case RECOMP_D3D_BLEND_INV_SRC_ALPHA:
        return D3D11_BLEND_INV_SRC_ALPHA;
    case RECOMP_D3D_BLEND_DST_ALPHA:
        return D3D11_BLEND_DEST_ALPHA;
    case RECOMP_D3D_BLEND_INV_DST_ALPHA:
        return D3D11_BLEND_INV_DEST_ALPHA;
    case RECOMP_D3D_BLEND_DST_COLOR:
        return alpha_channel ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case RECOMP_D3D_BLEND_INV_DST_COLOR:
        return alpha_channel ? D3D11_BLEND_INV_DEST_ALPHA
                             : D3D11_BLEND_INV_DEST_COLOR;
    case RECOMP_D3D_BLEND_SRC_ALPHA_SATURATE:
        return D3D11_BLEND_SRC_ALPHA_SAT;
    case RECOMP_D3D_BLEND_ONE:
        return D3D11_BLEND_ONE;
    default: {
        static bool warned;
        if (!warned) {
            warned = true;
            std::fprintf(stderr, "recomp d3d presenter: unknown blend factor %d; using ONE\n",
                static_cast<int>(factor));
        }
        return D3D11_BLEND_ONE;
    }
    }
}

D3D11_BLEND_OP hostBlendOp(RecompD3dBlendOp op)
{
    switch (op) {
    case RECOMP_D3D_BLEND_OP_MIN:
        return D3D11_BLEND_OP_MIN;
    case RECOMP_D3D_BLEND_OP_MAX:
        return D3D11_BLEND_OP_MAX;
    case RECOMP_D3D_BLEND_OP_SUBTRACT:
        return D3D11_BLEND_OP_SUBTRACT;
    case RECOMP_D3D_BLEND_OP_REVERSE_SUBTRACT:
        return D3D11_BLEND_OP_REV_SUBTRACT;
    case RECOMP_D3D_BLEND_OP_ADD:
        return D3D11_BLEND_OP_ADD;
    default: {
        static bool warned;
        if (!warned) {
            warned = true;
            std::fprintf(stderr, "recomp d3d presenter: unknown blend op %d; using ADD\n",
                static_cast<int>(op));
        }
        return D3D11_BLEND_OP_ADD;
    }
    }
}

#endif
