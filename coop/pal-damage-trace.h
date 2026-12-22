#ifndef CITH_PAL_DAMAGE_TRACE_H
#define CITH_PAL_DAMAGE_TRACE_H

/* Optional read-only diagnostics: set CITH_PAL_DAMAGE_TRACE=1 before launch. */
void pal_damage_trace_run(void (*stock)(void), const char *entry);
void __wrap_sub_00043960(void);
#ifndef CITH_COOP_DIRECT_HOOKS
void __wrap_sub_00043810(void);
void __wrap_sub_00043750(void);
#endif

#endif
