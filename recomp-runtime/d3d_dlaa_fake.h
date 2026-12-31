// SPDX-License-Identifier: GPL-3.0-or-later
/* What the tests' stand-in for NVIDIA's sl.interposer.dll (d3d_dlaa_fake.cpp)
   saw, and how it should fail. d3d_dlaa_test.cpp gets it from the DLL's
   fakeStreamline export. */
#ifndef DOA2U_RECOMP_D3D_DLAA_FAKE_H
#define DOA2U_RECOMP_D3D_DLAA_FAKE_H

#include "streamline/sl.h"
#include "streamline/sl_dlss.h"

struct FakeStreamline {
    // Set by the test.
    bool unsupported = false;     // no RTX GPU
    bool evaluate_error = false;  // slEvaluateFeature returns an error
    bool network_error = false;   // it returns eOk but logs that DLSS did not run, as NVIDIA's does
    unsigned probe_x = 0u, probe_y = 0u;
    // Seen by the DLL.
    unsigned inits = 0u, shutdowns = 0u, upgrades = 0u, evaluations = 0u, frees = 0u, tokens = 0u;
    bool named_project = false, plugin_folder = false, inputs_valid = false;
    sl::PreferenceFlags flags{};
    sl::RenderAPI api{};
    sl::Constants constants;
    sl::DLSSOptions options;
    unsigned char probe[4]{};     // the input colour at probe_x, probe_y (BGRA)
};

#endif
