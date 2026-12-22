/*
 * Defer per-emitter XACT 3D SetPosition / SetVelocity updates so the frame's
 * single IXACTEngine::CommitDeferredSettings (sub_000ECB70 -> sub_001EAA24)
 * applies them in O(N) instead of triggering O(N^2) commits per frame.
 *
 * Retail PAL passes DS3D_IMMEDIATE (0) on every 3D emitter position/velocity
 * update. In audio-dense levels such as Fridge A1 (40+ active 3D voices),
 * CXACT3D::CommitDeferredSettings walks every voice on every update, taking
 * per-voice IRQL and critical-section locks (~600k kernel calls/s).
 */
#include "hle.h"

HLE_ORIGINAL(CITH_XACT_SetPosition);
HLE_ORIGINAL(CITH_XACT_SetVelocity);

HLE_EXPORT(CITH_XACT_SetPosition)
{
    HLE_ARG(4) = 1u; /* DS3D_DEFERRED */
    HLE_CALL_ORIGINAL(CITH_XACT_SetPosition);
}

HLE_EXPORT(CITH_XACT_SetVelocity)
{
    HLE_ARG(4) = 1u; /* DS3D_DEFERRED */
    HLE_CALL_ORIGINAL(CITH_XACT_SetVelocity);
}
