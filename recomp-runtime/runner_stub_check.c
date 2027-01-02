/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Stands in for the generated program (recomp_dispatch.c) when
   RECOMP_BUILD_RUNNER_STUB_CHECK builds the shipping runners in public CI,
   where there is no game to lift. The runners compile and link, but run no game. */
#include "recomp_funcs.h"

#include <stddef.h>

recomp_func_t recomp_lookup(uint32_t guest_address)
{
    (void)guest_address;
    return NULL;
}
