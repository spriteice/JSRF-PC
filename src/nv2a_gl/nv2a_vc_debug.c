/* The vertex cache's debugging switches (nv2a_vc_debug.h). Drawn out of
 * nv2a_vc.c as it was. */

#include "nv2a_vc_debug.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The debugging switches that read a draw's converted vertices back. All
 * of them are RECOMP_GL_*; these are the RECOMP_GL_* that are not. */
#if defined(_WIN32)
#  define VC_ENVIRON _environ
#else
extern char **environ;
#  define VC_ENVIRON environ
#endif
const char *nv2a_vc_debug_switch(void)
{
    static const char *const fine[] = {
        "SCALE", "READBACK", "PRESENTER", "PROFILE", "VCACHE",
        /* This scan sees the raw environment, including retired probes.
         * Old settings for them must leave the vertex cache alone. */
        "CHARDIAG", "CURTAIN", "DARKHUNT", "DARKHUNT_AFTER",
        "DARKHUNT_DROP", "DARKHUNT_TRIS", "HUGE",
        "VCACHE_MB", "VCACHE_VERIFY", "ANISO", "MIPMAP", "DEPTHCLAMP",
        "TEXHASH_FULL", "HEAP_FIRST",
        /* a method count, textures */
        "UNHANDLED", "DXT",
        /* the stencil buffer drawn in place of the batches sent a vertex at a
         * time (imm_draw), which never use the cache */
        "STENCILVIS",
        /* GL errors after every draw (gl_error_check): reads nothing back */
        "ERRORS_PER_DRAW",
        /* the frame dumps: taken at the flip, from the picture */
        "DUMP_FB", "DUMP_AFTER", "DUMP_EVERY", "DUMP_3D", "DUMP_TRIS",
        "DUMP_CHARS", "DUMP_DEPTH",
        /* the see-through fix's census, and its see-through pixels drawn in
         * place (nv2a_seethru.h): a draw's state and order */
        "SEETHRU_LOG", "SEETHRU_HOLD",
        /* 2D upscaling's census: a texture's verdict, from its cache entry */
        "UPSCALE_LOG", NULL
    };
    static char name[64];
    char **e;
    for (e = VC_ENVIRON; e && *e; e++) {
        const char *s = *e, *eq;
        size_t n;
        int k, ok = 0;
        if (strncmp(s, "RECOMP_GL_", 10)) continue;
        eq = strchr(s, '=');
        n = eq ? (size_t)(eq - s) : strlen(s);
        for (k = 0; fine[k]; k++)
            if (strlen(fine[k]) == n - 10 && !strncmp(s + 10, fine[k], n - 10)) { ok = 1; break; }
        if (ok) continue;
        snprintf(name, sizeof name, "%.*s", (int)n, s);
        return name;
    }
    return NULL;
}
