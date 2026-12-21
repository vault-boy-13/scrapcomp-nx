#pragma once

#include <math.h>
#include <stdint.h>

/* Load the guest's explicit integer bit and 15-bit exponent into the
 * runtime's double stack. The host long double layout varies by platform. */
static inline double scrap_load_m80(uint32_t address)
{
    uint64_t significand = MEM32(address);
    significand |= (uint64_t)MEM32(address + 4) << 32;
    uint16_t sign_exponent = MEM16(address + 8);
    unsigned exponent = sign_exponent & 0x7fff;
    double magnitude;
    if (exponent == 0x7fff) {
        magnitude = significand == (UINT64_C(1) << 63) ? INFINITY : NAN;
    } else if (exponent && !(significand >> 63)) {
        magnitude = NAN; /* unsupported unnormal encoding */
    } else {
        int unbiased = (exponent ? (int)exponent : 1) - 16383;
        magnitude = ldexp((double)significand, unbiased - 63);
    }
    return copysign(magnitude, sign_exponent & 0x8000 ? -1.0 : 1.0);
}
