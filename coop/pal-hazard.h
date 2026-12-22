#ifndef CITH_PAL_HAZARD_H
#define CITH_PAL_HAZARD_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t actor, visit;
    unsigned kind, room;
    float dt, applied;
    double elapsed, target;
    bool synchronized, active;
} PalHazardStepState;

#ifndef CITH_TARGET_PS2
void __wrap_sub_000B2DD0(void);
void __wrap_sub_000AE480(void);
void __wrap_sub_000B0DE0(void);
void __wrap_sub_0003A740(void);
#else
void pal_hazard_on_create(unsigned kind, uint32_t actor, bool authored,
                          uint32_t record, uint32_t first, unsigned placement_id);
bool pal_hazard_step_pre(unsigned kind, uint32_t actor, uint32_t timeline,
                         float dt, uint32_t skip_events,
                         PalHazardStepState *st, float *applied_out);
void pal_hazard_step_post(const PalHazardStepState *st);

uint32_t pal_hazard_stock_level(void);
uint32_t pal_hazard_stock_room(void);
uint32_t pal_hazard_stock_placements(void);
double   pal_hazard_stock_period(uint32_t actor, uint32_t timeline);
void     pal_hazard_stock_seek(uint32_t actor, uint32_t timeline, float offset, unsigned kind);
float    pal_hazard_stock_on_duration(uint32_t actor, uint32_t timeline, uint32_t row);
void     pal_hazard_stock_emit_start(uint32_t actor, uint32_t row, float full);
void     pal_hazard_stock_emit_stop(uint32_t actor);
void     pal_hazard_stock_grate_clear(uint32_t actor);
void     pal_hazard_stock_grate_step(uint32_t actor, float dt);
#endif

#endif
