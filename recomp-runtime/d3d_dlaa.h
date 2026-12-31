// SPDX-License-Identifier: GPL-3.0-or-later
/* NVIDIA DLAA (DLSS at native resolution) through NVIDIA Streamline, for the
   Direct3D 11 presenter. The port ships none of NVIDIA's DLLs: the player puts
   them in the dlss/ folder beside the launcher, and this loads sl.interposer.dll
   from there at run time after checking NVIDIA's signature. Every failure prints
   one line and returns false, and the presenter keeps its other anti-aliasing.
   d3d_dlaa_d3d11.h holds the passes around it. */
#ifndef DOA2U_RECOMP_D3D_DLAA_H
#define DOA2U_RECOMP_D3D_DLAA_H

#include "d3d_motion.h"

#include <cstdint>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Resource;
struct IDXGISwapChain;

struct RecompDlaaFrame {
    ID3D11DeviceContext *context = nullptr;
    ID3D11Resource *color = nullptr;   // the jittered scene, 0 to 1 and gamma-encoded
    ID3D11Resource *output = nullptr;  // same size, with an unordered access view
    ID3D11Resource *depth = nullptr;
    ID3D11Resource *motion = nullptr;  // d3d_motion.h's vectors
    uint32_t width = 0u, height = 0u;
    RecompMotionCamera camera{}, previous{};
    float jitter[2]{};                 // host pixels
    bool reset = false;                // nothing carries over from the last evaluation
};

/* The folder with NVIDIA's DLLs, UTF-8. verify replaces the signature check in
   tests, whose stand-in DLL has none; no setting or variable reaches it. */
void recomp_dlaa_configure(const std::string &folder, bool (*verify)(const wchar_t *path) = nullptr);

/* Loads and starts Streamline for device, and puts its proxy in *swap_chain:
   Streamline counts frames in Present. The proxy takes over the reference. */
bool recomp_dlaa_start(ID3D11Device *device, IDXGISwapChain **swap_chain);

/* Writes frame.output. False stops it for good: the caller turns DLAA off. */
bool recomp_dlaa_evaluate(const RecompDlaaFrame &frame);

// Frees what the last evaluations kept on the GPU; the next one starts again.
void recomp_dlaa_release();

// Shuts Streamline down, after the swap chain proxy's release and before the device's.
void recomp_dlaa_stop();

#endif
