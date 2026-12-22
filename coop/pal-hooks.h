#ifndef CITH_PAL_HOOKS_H
#define CITH_PAL_HOOKS_H

/* Register toolkit callback hooks (RHI tinting, D3D8 swap/draw, menu clicks) once at startup. */
void pal_coop_install_hooks(void);

#endif
