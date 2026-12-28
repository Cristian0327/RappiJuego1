#include "Templates/Function.h"
#include "CoreGlobals.h"
#include "HAL/PlatformOutputDevices.h"
#include "Misc/DelayedAutoRegister.h"

#if PLATFORM_WINDOWS && IS_MONOLITHIC && !UE_BUILD_SHIPPING
namespace
{
// UE 5.8 queries optional profiling metadata before initializing GWarn.
// A read-only Windows profile must be able to report the error and keep playing.
FDelayedAutoRegisterHelper InitializeEarlyFeedback(
    EDelayedRegisterRunPhase::StartOfEnginePreInit, []
    {
        if (GWarn == nullptr)
        {
            GWarn = FPlatformOutputDevices::GetFeedbackContext();
        }
    });
}
#endif
