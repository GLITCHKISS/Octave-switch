#pragma once

// libnx (<switch.h>) for the Switch's own files, with its types that share a name with Octave's renamed: its PcmFormat
// (Octave's Audio.h has one) and TimerType (Engine/TimerManager.h). Include this, never <switch.h> itself.
#define PcmFormat NxPcmFormat
#define TimerType NxTimerType
#include <switch.h>
#undef PcmFormat
#undef TimerType
