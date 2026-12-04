/* Included in the pinned interpreter after its opcode definitions.
 * Generated blocks contain fixed-cycle ALU and plain memory/register moves.
 * The APU lock serializes execution with program writes. A write to P,
 * bootstrap, reset or replay restore clears the cached block guards. */
static dsp_core_t *gp_aot_owner;
static uint32_t gp_aot_checked, gp_aot_valid;

void dsp56k_forget_gp_aot(dsp_core_t *dsp)
{
    if (gp_aot_owner == dsp)
        gp_aot_checked = gp_aot_valid = 0;
}

#if !defined(DSP_COUNT_IPS)
static void gp_aot_report_first(void)
{
    static bool logged;
    if (!logged) {
        fprintf(stderr, "[GP-AOT] executing validated GP program blocks\n");
        logged = true;
    }
}

static inline bool gp_aot_can_run(const dsp_core_t *dsp, int remaining,
                                  uint32_t first, uint32_t last, unsigned cycles)
{
    if (remaining < (int)cycles || dsp->is_idle || dsp->loop_rep ||
        dsp->interrupt_counter || dsp->interrupt_state == DSP_INTERRUPT_DISABLED)
        return false;
    /* A DO boundary at the last instruction uses the normal epilogue.
     * An interior boundary could redirect execution before the block ends. */
    uint32_t loop_end = dsp->registers[DSP_REG_LA];
    return !(dsp->registers[DSP_REG_SR] & (1u << DSP_SR_LF)) ||
           loop_end < first || loop_end >= last;
}

static inline unsigned gp_aot_iterations(const dsp_core_t *dsp, int remaining,
                                        uint32_t first, uint32_t last, unsigned cycles)
{
    if (!(dsp->registers[DSP_REG_SR] & (1u << DSP_SR_LF)) ||
        dsp->registers[DSP_REG_LA] != last || dsp->registers[DSP_REG_SSH] != first)
        return 1;
    unsigned loop_count = dsp->registers[DSP_REG_LC] & 0xffff;
    if (!loop_count)
        loop_count = 0x10000;
    unsigned budget_count = (unsigned)remaining / cycles;
    unsigned iterations = loop_count < budget_count ? loop_count : budget_count;
    static bool logged;
    if (iterations > 1 && !logged) {
        fprintf(stderr, "[GP-AOT] batched DO loop iterations\n");
        logged = true;
    }
    return iterations;
}

static inline int gp_aot_finish(dsp_core_t *dsp, int remaining, uint32_t last,
                                uint32_t opcode, unsigned cycles, unsigned last_cycles)
{
    dsp->disasm_memory_ptr = 0;
    dsp->cur_inst = opcode;
    dsp->cur_inst_len = 1;
    dsp->instr_cycle = last_cycles;
    dsp->pc = last;
    dsp_postexecute_update_pc(dsp);
    if (dsp->interrupt_counter || dsp->interrupt_state == DSP_INTERRUPT_DISABLED)
        dsp_postexecute_interrupts(dsp);
    dsp->num_inst += cycles;
    dsp->cycle_count += cycles;
    return remaining - (int)cycles;
}

static inline void gp_aot_mac_positive(dsp_core_t *dsp, unsigned lhs, unsigned rhs,
                                       unsigned acc, bool round, emu_func_t fallback)
{
    uint32_t hi = dsp->registers[DSP_REG_A2 + acc];
    uint32_t mid = dsp->registers[DSP_REG_A1 + acc];
    uint32_t low = dsp->registers[DSP_REG_A0 + acc];
    if (hi > 0xff || (mid | low) > 0xffffff) {
        fallback(dsp);
        return;
    }

    /* Keep the native product packed through the add. The interpreter sets
     * V/L before rounding, and E/U/N/Z from the final accumulator. */
    const uint64_t mask56 = UINT64_C(0x00ffffffffffffff);
    const int32_t sign = 1 << 23;
    int32_t a = (int32_t)((dsp->registers[lhs] & 0xffffff) ^ sign) - sign;
    int32_t b = (int32_t)((dsp->registers[rhs] & 0xffffff) ^ sign) - sign;
    uint64_t product = (uint64_t)((int64_t)a * b * 2) & mask56;
    uint64_t old = ((uint64_t)hi << 48) | ((uint64_t)mid << 24) | low;
    uint64_t sum = (old + product) & mask56;
    bool overflow = ((sum ^ old) & (sum ^ product)) >> 55;
    if (round && !(dsp->registers[DSP_REG_SR] & (3u << DSP_SR_S0))) {
        sum += UINT64_C(1) << 23;
        if (!(sum & 0xffffff))
            sum &= ~(UINT64_C(1) << 24);
        sum &= ~UINT64_C(0xffffff);
    }
    uint32_t dest[3] = { (uint32_t)(sum >> 48) & 0xff, (uint32_t)(sum >> 24) & 0xffffff,
                         (uint32_t)sum & 0xffffff };
    if (round && (dsp->registers[DSP_REG_SR] & (3u << DSP_SR_S0)))
        dsp_rnd56(dsp, dest);
    dsp->registers[DSP_REG_A2 + acc] = dest[0];
    dsp->registers[DSP_REG_A1 + acc] = dest[1];
    dsp->registers[DSP_REG_A0 + acc] = dest[2];
    emu_ccr_update_e_u_n_z(dsp, dest[0], dest[1], dest[2]);
    dsp->registers[DSP_REG_SR] &= BITMASK(16) - (1u << DSP_SR_V);
    if (overflow)
        dsp->registers[DSP_REG_SR] |= (1u << DSP_SR_L) | (1u << DSP_SR_V);
}

#include "gp_aot_blocks.inc"
#endif

static int gp_aot_dispatch(dsp_core_t *dsp, int remaining)
{
#if !defined(DSP_COUNT_IPS)
    if (TRACE_DSP_DISASM || trace_event_get_state(TRACE_DSP56K_EXECUTE_INSTRUCTION_DISASM))
        return remaining;
    switch (dsp->pc) {
#define SCRAP_GP_AOT_CASES
#include "gp_aot_blocks.inc"
#undef SCRAP_GP_AOT_CASES
    default:
        break;
    }
#endif
    return remaining;
}

int dsp56k_run_gp_aot(dsp_core_t *dsp, int remaining)
{
    if (gp_aot_owner != dsp) {
        gp_aot_owner = dsp;
        gp_aot_checked = gp_aot_valid = 0;
    }
    while (remaining > 0) {
        int after = gp_aot_dispatch(dsp, remaining);
        if (after != remaining) {
            remaining = after;
        } else {
            dsp56k_execute_instruction(dsp);
            remaining -= dsp->instr_cycle;
            dsp->cycle_count += dsp->instr_cycle;
        }
        if (dsp->is_idle)
            break;
    }
    return remaining;
}
