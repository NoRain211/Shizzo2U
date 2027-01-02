/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_COSTUME_MANIFEST_H
#define DOA2U_RECOMP_COSTUME_MANIFEST_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Each costume importer (tools/import_doa*_costumes.py) lists the costumes it owns in
   one of these files in its mod's costumes directory, in this order: DOA1, DOA1U,
   DOA2: Hardcore, DOA3, DOA4, DOA5. */
enum { RECOMP_COSTUME_MANIFEST_COUNT = 6 };
extern const char *const recomp_costume_manifests[RECOMP_COSTUME_MANIFEST_COUNT];

/* Reads `<costumes_dir>/<manifest_name>` and checks whether its `"stems"` map
   explicitly claims `target_rel` (e.g. `"costumes/05/s00_1"`). Validates the
   complete JSON document before accepting any claim. */
bool recomp_costume_manifest_claims(const char *manifest_path, const char *target_rel,
    char *orig_out, size_t orig_size);

/* Every costume the manifests in one costumes directory claim, as lowercase
   `costumes/<cc>/<stem>`. Load false means out of memory; free it either way. */
typedef char RecompCostumeClaim[96];
typedef struct RecompCostumeClaims {
    RecompCostumeClaim *rels;
    size_t count, capacity;
    bool failed;
} RecompCostumeClaims;
bool recomp_costume_claims_load(const char *costumes_dir, RecompCostumeClaims *claims);
bool recomp_costume_claims_has(const RecompCostumeClaims *claims, const char *rel);
void recomp_costume_claims_free(RecompCostumeClaims *claims);

#ifdef __cplusplus
}
#endif

#endif
