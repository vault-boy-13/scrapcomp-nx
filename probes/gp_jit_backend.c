/* Host-only DSP56300 differential adapter. MCPX memory mappings and interrupt
 * slots follow Matt Borgerson's xemu DSP JIT integration (GPL-2.0-or-later). */
#include "gp_jit_backend.h"

#include <dsp56300.h>
#include <stdlib.h>
#include <string.h>

enum { MIX_ALIAS = 0xc00 };
static const unsigned interrupt_slots[] = { 0, 2, 1, 4 };

struct GpJit {
    Dsp56300Jit *engine;
    DSPState *dsp;
    uint32_t xram[DSP_XRAM_SIZE];
    uint32_t yram[DSP_YRAM_SIZE];
    uint32_t pram[DSP_PRAM_SIZE];
};

static uint32_t read_peripheral(void *opaque, uint32_t address)
{
    GpJit *jit = opaque;
    return jit->dsp->core.read_peripheral(&jit->dsp->core, address);
}

static void write_peripheral(void *opaque, uint32_t address, uint32_t value)
{
    GpJit *jit = opaque;
    dsp_core_t *core = &jit->dsp->core;
    core->write_peripheral(core, address, value);
    if (core->is_idle)
        dsp56300_set_halt_requested(jit->engine, true);
}

static uint32_t read_dma(void *opaque, int space, uint32_t address)
{
    return dsp56300_read_memory(opaque, (Dsp56300MemSpace)space, address);
}

static void write_dma(void *opaque, int space, uint32_t address, uint32_t value)
{
    dsp56300_write_memory(opaque, (Dsp56300MemSpace)space, address, value);
}

GpJit *gp_jit_create(DSPState *dsp)
{
    GpJit *jit = calloc(1, sizeof(*jit));
    if (!jit)
        return NULL;
    Dsp56300MemoryRegion x[] = {
        {0, DSP_XRAM_SIZE, DSP56300_REGION_BUFFER, {.buffer = {jit->xram, 0}}},
        {DSP_MIXBUFFER_BASE, DSP_MIXBUFFER_BASE + DSP_MIXBUFFER_SIZE,
         DSP56300_REGION_BUFFER, {.buffer = {jit->xram, MIX_ALIAS}}},
        {DSP_PERIPH_BASE, DSP_PERIPH_BASE + DSP_PERIPH_SIZE, DSP56300_REGION_CALLBACK,
         {.callback = {jit, read_peripheral, write_peripheral}}},
    };
    Dsp56300MemoryRegion y = {0, DSP_YRAM_SIZE, DSP56300_REGION_BUFFER, {.buffer = {jit->yram, 0}}};
    Dsp56300MemoryRegion p = {0, DSP_PRAM_SIZE, DSP56300_REGION_BUFFER, {.buffer = {jit->pram, 0}}};
    Dsp56300CreateInfo info = {.memory_map = {
        .x_regions = x, .x_count = sizeof(x) / sizeof(x[0]),
        .y_regions = &y, .y_count = 1, .p_regions = &p, .p_count = 1,
    }};
    jit->dsp = dsp;
    jit->engine = dsp56300_create(&info);
    if (!jit->engine) {
        free(jit);
        return NULL;
    }
    dsp->dma.mem_opaque = jit->engine;
    dsp->dma.mem_read = read_dma;
    dsp->dma.mem_write = write_dma;
    dsp56300_dump_profile(jit->engine, "gp-jit-blocks.txt");
    return jit;
}

bool gp_jit_run_frame(GpJit *jit, bool realtime)
{
    DSPState *dsp = jit->dsp;
    dsp_core_t *core = &dsp->core;
    memcpy(jit->xram, core->xram, MIX_ALIAS * sizeof(uint32_t));
    memcpy(jit->xram + MIX_ALIAS, core->mixbuffer, sizeof(core->mixbuffer));
    memcpy(jit->yram, core->yram, sizeof(jit->yram));
    if (memcmp(jit->pram, core->pram, sizeof(jit->pram))) {
        memcpy(jit->pram, core->pram, sizeof(jit->pram));
        dsp56300_invalidate_cache(jit->engine);
    }
    Dsp56300State state = {
        .pc = core->pc, .pc_advance = 1, .pc_on_rep = core->pc_on_rep != 0,
        .cycle_count = core->cycle_count, .cycle_budget = dsp->save_cycles,
        .loop_rep = core->loop_rep != 0, .halt_requested = core->is_idle,
        .interrupts = {
            .state = (uint8_t)core->interrupt_state,
            .vector_addr = core->interrupt_instr_fetch,
            .saved_pc = core->interrupt_save_pc,
            .pipeline_stage = (uint8_t)core->interrupt_pipeline_count,
            .ipl_to_raise = (uint8_t)core->interrupt_ipl_to_raise,
        },
    };
    memcpy(state.registers, core->registers, sizeof(state.registers));
    memcpy(state.stack, core->stack, sizeof(state.stack));
    for (unsigned i = 0; i < 4; ++i) {
        unsigned slot = interrupt_slots[i];
        state.interrupts.ipl[slot] = (int8_t)core->interrupt_ipl[i];
        state.interrupts.pending_bits[0] |= (uint64_t)(core->interrupt_is_pending[i] != 0) << slot;
    }
    for (unsigned i = 0; i < 8; ++i) {
        if (state.registers[DSP_REG_M0 + i] == 0xffff)
            state.registers[DSP_REG_M0 + i] = 0xffffff;
        if (state.registers[DSP_REG_N0 + i] & 0x8000)
            state.registers[DSP_REG_N0 + i] |= 0xff0000;
    }
    dsp56300_set_state(jit->engine, &state);
    do {
        dsp56300_run(jit->engine, 1000);
        if (dsp56300_cycle_count(jit->engine) > 1000000)
            return false;
    } while (realtime && !dsp56300_halt_requested(jit->engine));

    dsp56300_get_state(jit->engine, &state);
    core->pc = state.pc;
    core->pc_on_rep = state.pc_on_rep;
    core->cycle_count = state.cycle_count;
    dsp->save_cycles = state.cycle_budget;
    core->loop_rep = state.loop_rep;
    core->is_idle = state.halt_requested;
    core->interrupt_state = state.interrupts.state;
    core->interrupt_instr_fetch = (uint16_t)state.interrupts.vector_addr;
    core->interrupt_save_pc = (uint16_t)state.interrupts.saved_pc;
    core->interrupt_pipeline_count = state.interrupts.pipeline_stage;
    core->interrupt_ipl_to_raise = state.interrupts.ipl_to_raise;
    core->interrupt_counter = 0;
    for (unsigned i = 0; i < 4; ++i) {
        unsigned slot = interrupt_slots[i];
        core->interrupt_ipl[i] = state.interrupts.ipl[slot];
        core->interrupt_is_pending[i] = (state.interrupts.pending_bits[0] >> slot) & 1;
        core->interrupt_counter += core->interrupt_is_pending[i];
    }
    for (unsigned i = 0; i < 8; ++i) {
        if (state.registers[DSP_REG_M0 + i] == 0xffffff)
            state.registers[DSP_REG_M0 + i] = 0xffff;
        uint32_t n = state.registers[DSP_REG_N0 + i];
        if ((n & 0xff8000) == 0xff8000)
            state.registers[DSP_REG_N0 + i] = n & 0xffff;
    }
    memcpy(core->registers, state.registers, sizeof(state.registers));
    memcpy(core->stack, state.stack, sizeof(state.stack));
    memcpy(core->xram, jit->xram, MIX_ALIAS * sizeof(uint32_t));
    memcpy(core->mixbuffer, jit->xram + MIX_ALIAS, sizeof(core->mixbuffer));
    memcpy(core->yram, jit->yram, sizeof(jit->yram));
    memcpy(core->pram, jit->pram, sizeof(jit->pram));
    return true;
}

void gp_jit_destroy(GpJit *jit)
{
    if (!jit)
        return;
    dsp56300_dump_profile(jit->engine, "gp-jit-blocks.txt");
    Dsp56300JitStats stats;
    dsp56300_get_jit_stats(jit->engine, &stats);
    fprintf(stderr, "[GP-JIT] compiles=%llu invalidations=%llu block_entries=%llu\n",
            (unsigned long long)stats.compiles, (unsigned long long)stats.invalidations,
            (unsigned long long)stats.block_entries);
    dsp56300_destroy(jit->engine);
    free(jit);
}
