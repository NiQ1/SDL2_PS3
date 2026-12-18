/* SILK's resampler for the SPU program, without the downsampling filter:
   the decoder only resamples up, to 48 kHz, and the local store has no room
   for code it doesn't use */
#include "config.h"
#include "resampler_private.h"
#define silk_resampler_private_down_FIR(S, out, in, inLen) ((void)0)
#include "../../../../../../external/opus-1.5.2/silk/resampler.c"
