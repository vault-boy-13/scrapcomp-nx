#pragma once

#include <deko3d.h>
#include <stdint.h>

/* Programs and all three DkShader objects stay at stable addresses until
 * PFIFO has quiesced and the graphics queue is idle. */
typedef struct {
    uint64_t id;
    const DkShader *vertex, *fragment, *fragment_no_alpha;
    uint16_t inputs, const_rows;
} Program;
