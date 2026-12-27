// Package record injection
#include "package.h"
#include "../config/config.h"
#include "../resolver/resolver.h"
#include "../util/log.h"
#include <string.h>

typedef int (*fn_UtlVecGrow)(void *vec, int grow_by);
static fn_UtlVecGrow g_utlvec_grow = NULL;

#define PKGPARSE_GROW_BL_OFF    0x258

#if !defined(__x86_64__)
static fn_UtlVecGrow decode_bl(uintptr_t bl_site) {
    uint32_t w = *(uint32_t *)bl_site;
    if ((w & 0xFC000000u) != 0x94000000u)
        return NULL;
    int32_t imm26 = (int32_t)(w & 0x03FFFFFFu);
    if (imm26 & 0x02000000)
        imm26 |= 0xFC000000;
    return (fn_UtlVecGrow)(bl_site + ((intptr_t)imm26 << 2));
}
#endif

#if defined(__x86_64__)
// x86_64 1794536281: BParseFromBuffer calls CUtlVector<int>::Grow via
// `call rel32` at +0x282 (rdi=&apps vec, esi=grow_by; verified in disassembly,
// grow fn at 0xd9908 has the same shape as the arm64 helper).
#define PKGPARSE_GROW_CALL_OFF 0x282

static fn_UtlVecGrow decode_call(uintptr_t site) {
    if (*(const uint8_t *)site != 0xE8) return NULL;
    int32_t rel;
    memcpy(&rel, (const void *)(site + 1), sizeof(rel));
    return (fn_UtlVecGrow)(site + 5 + (intptr_t)rel);
}
#endif

void sx_pkg_set_helpers(uintptr_t pkg_parse) {
    if (!pkg_parse) {
        SX_WARN("[pkg] PkgParse address unresolved, package injection disabled");
        return;
    }
#if defined(__x86_64__)
    g_utlvec_grow = decode_call(pkg_parse + PKGPARSE_GROW_CALL_OFF);
    if (g_utlvec_grow && !sx_is_function_prologue((uintptr_t)g_utlvec_grow))
        g_utlvec_grow = NULL;
#else
    g_utlvec_grow = decode_bl(pkg_parse + PKGPARSE_GROW_BL_OFF);
#endif
    if (g_utlvec_grow) {
        SX_DBG("[pkg] PkgParse: derived UtlVecGrow(sub_F029C) @ %p",
               (void *)g_utlvec_grow);
    } else {
#if defined(__x86_64__)
        SX_WARN("[pkg] PkgParse: CALL decode failed @ +0x%x, package injection "
                "disabled", PKGPARSE_GROW_CALL_OFF);
#else
        SX_WARN("[pkg] PkgParse: BL decode failed @ +0x%x, package injection "
                "disabled", PKGPARSE_GROW_BL_OFF);
#endif
    }
}

static int utlvec_append_unique_int(CUtlVecInt_t *vec, int32_t val) {
    for (int32_t i = 0; i < vec->count; i++) {
        if (vec->base && vec->base[i] == val)
            return 0;
    }

    if (vec->count >= vec->cap) {
        if (!g_utlvec_grow) return 0;
        g_utlvec_grow(vec, (vec->count + 1) - vec->cap);
        if (vec->count >= vec->cap)
            return 0;
    }
    if (!vec->base)
        return 0;
    vec->base[vec->count] = val;
    vec->count++;
    return 1;
}

void sx_pkg_inject(CPackageInfo_t *pkg) {
    sx_config_t *g_cfg = sx_config_current;
    if (!g_cfg) return;

    uint32_t pkgid = pkg->packageId;
    if (!sx_config_has_package(g_cfg, (int)pkgid))
        return;

    int apps_added = 0, depots_added = 0;

    for (int i = 0; i < g_cfg->app_count; i++) {
        uint32_t appid = (uint32_t)g_cfg->app_ids[i];
        if (appid == 0) continue;

        apps_added += utlvec_append_unique_int(&pkg->apps, (int32_t)appid);

        int depots[SX_CONFIG_MAX_DEPOTS];
        int nd = sx_config_app_depots(g_cfg, (int)appid, depots,
                                      SX_CONFIG_MAX_DEPOTS);
        for (int d = 0; d < nd; d++)
            depots_added += utlvec_append_unique_int(&pkg->depots, depots[d]);
    }

    if (apps_added || depots_added) {
        SX_LOG("PkgParse: package %u INJECTED %d app(s) + %d depot(s) "
               "(record now has %d apps, %d depots)",
               pkgid, apps_added, depots_added, pkg->apps.count, pkg->depots.count);
    }
}
