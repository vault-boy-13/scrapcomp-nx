#include "gp_replay.h"

#include <stdlib.h>
#include <string.h>

#ifdef GP_REPLAY_PROFILE
#include <windows.h>
#endif

#ifdef GP_REPLAY_WITH_JIT
#include "gp_jit_backend.h"

static void report_stack_difference(const dsp_core_t *actual, const dsp_core_t *expected)
{
    for (unsigned bank = 0; bank < 2; ++bank) {
        for (unsigned word = 0; word < 16; ++word) {
            if (actual->stack[bank][word] != expected->stack[bank][word]) {
                fprintf(stderr, "[GP-JIT] stack[%u][%u]=%06x/%06x SP=%02x/%02x (JIT/interpreter)\n",
                        bank, word, actual->stack[bank][word], expected->stack[bank][word],
                        actual->registers[DSP_REG_SP], expected->registers[DSP_REG_SP]);
                return;
            }
        }
    }
}
#endif
/* GPR1 uses little-endian values. Store DSP state, never host pointers,
 * interpreter instruction-cache entries, or disassembly/debug state. */
#define GP_REPLAY_MAGIC 0x31525047u
#define GP_REPLAY_FILE "gp-replay.bin"
#define GP_REPLAY_PENDING GP_REPLAY_FILE ".part"
#define GP_REPLAY_MAX_FRAMES 256u
#define GP_REPLAY_MAX_TRANSFER (1024u * 1024u)

#define DSP_STATE_WORDS(F) \
    F(core.pc) F(core.is_idle) F(core.cycle_count) F(core.instr_cycle) \
    F(core.loop_rep) F(core.pc_on_rep) F(core.interrupt_state) \
    F(core.interrupt_instr_fetch) F(core.interrupt_save_pc) \
    F(core.interrupt_counter) F(core.interrupt_ipl_to_raise) \
    F(core.interrupt_pipeline_count) F(dma.configuration) F(dma.control) \
    F(dma.start_block) F(dma.next_block) F(dma.error) F(dma.eol) \
    F(dma.dma_read_count) F(interrupts)

#define DSP_STATE_ARRAYS(F) \
    F(core.registers) F(core.stack) F(core.xram) F(core.yram) F(core.pram) \
    F(core.mixbuffer) F(core.periph) F(core.interrupt_ipl) F(core.interrupt_is_pending)

static bool state_io(FILE *file, DSPState *dsp, bool read)
{
    int32_t saved_cycles = dsp->save_cycles;
    if (read) {
        if (fread(&saved_cycles, sizeof(saved_cycles), 1, file) != 1)
            return false;
        dsp->save_cycles = saved_cycles;
        memset((void *)dsp->core.pram_opcache, 0, sizeof(dsp->core.pram_opcache));
#ifdef XBOXRECOMP_GP_AOT
        dsp56k_forget_gp_aot(&dsp->core);
#endif
    } else if (fwrite(&saved_cycles, sizeof(saved_cycles), 1, file) != 1) {
        return false;
    }

#define WORD(field) do { \
        uint32_t word = (uint32_t)dsp->field; \
        if (read) { \
            if (fread(&word, sizeof(word), 1, file) != 1) return false; \
            dsp->field = word; \
        } else if (fwrite(&word, sizeof(word), 1, file) != 1) return false; \
    } while (0);
#define ARRAY(field) do { \
        if (read) { \
            if (fread(&dsp->field, sizeof(dsp->field), 1, file) != 1) return false; \
        } else if (fwrite(&dsp->field, sizeof(dsp->field), 1, file) != 1) return false; \
    } while (0);
    DSP_STATE_WORDS(WORD)
    DSP_STATE_ARRAYS(ARRAY)
#undef WORD
#undef ARRAY
    return true;
}

static const char *state_difference(const DSPState *actual, const DSPState *expected)
{
    if (actual->save_cycles != expected->save_cycles)
        return "save_cycles";
#define WORD(field) if (actual->field != expected->field) return #field;
#define ARRAY(field) if (memcmp(&actual->field, &expected->field, sizeof(actual->field))) return #field;
    DSP_STATE_WORDS(WORD)
    DSP_STATE_ARRAYS(ARRAY)
#undef WORD
#undef ARRAY
    return NULL;
}

static struct {
    FILE *file;
    uint32_t frame, start, count;
    bool configured, active;
} recorder;

static void capture_error(const char *detail)
{
    fprintf(stderr, "[GP-REPLAY] capture failed: %s\n", detail);
    if (recorder.file)
        fclose(recorder.file);
    recorder.file = NULL;
    recorder.active = false;
    recorder.count = 0;
}

void gp_replay_begin(DSPState *dsp, bool realtime)
{
    if (!recorder.configured) {
        recorder.configured = true;
        const char *spec = getenv("RECOMP_GP_REPLAY");
        unsigned start, count;
        char tail;
        if (!spec)
            return;
        if (sscanf(spec, "%u,%u%c", &start, &count, &tail) != 2 ||
            start > 600 || !count || count > GP_REPLAY_MAX_FRAMES) {
            capture_error("expected GP active seconds 0..600, frame count 1..256");
            return;
        }
        recorder.start = start * 1500;
        recorder.count = count;
    }
    if (!recorder.count)
        return;
    uint32_t frame = recorder.frame++;
    if (frame < recorder.start)
        return;
    if (!recorder.file) {
        uint32_t header[] = { GP_REPLAY_MAGIC, frame, recorder.count };
        recorder.file = fopen(GP_REPLAY_PENDING, "wb");
        if (!recorder.file || fwrite(header, sizeof(header), 1, recorder.file) != 1) {
            capture_error("opening gp-replay.bin");
            return;
        }
    }
    uint32_t mode = realtime;
    if (fwrite(&mode, sizeof(mode), 1, recorder.file) != 1 ||
        !state_io(recorder.file, dsp, false)) {
        capture_error("writing GP input state");
        return;
    }
    recorder.active = true;
}

void gp_replay_transfer(bool fifo, bool write, uint32_t address,
                        const uint8_t *bytes, size_t size)
{
    if (!recorder.active)
        return;
    uint32_t header[] = { 1u + fifo, write, address, (uint32_t)size };
    if (size > GP_REPLAY_MAX_TRANSFER ||
        fwrite(header, sizeof(header), 1, recorder.file) != 1 ||
        fwrite(bytes, 1, size, recorder.file) != size)
        capture_error("writing GP DMA transfer");
}

void gp_replay_end(DSPState *dsp)
{
    if (!recorder.active)
        return;
    recorder.active = false;
    uint32_t end = 0;
    if (fwrite(&end, sizeof(end), 1, recorder.file) != 1 ||
        !state_io(recorder.file, dsp, false)) {
        capture_error("writing GP output state");
        return;
    }
    if (!--recorder.count) {
        int error = fclose(recorder.file);
        recorder.file = NULL;
        if (error || rename(GP_REPLAY_PENDING, GP_REPLAY_FILE))
            capture_error("finalizing gp-replay.bin");
        else
            fprintf(stderr, "[GP-REPLAY] capture complete\n");
    }
}

typedef struct {
    FILE *file;
    uint32_t frame, transfers;
    uint8_t payload[GP_REPLAY_MAX_TRANSFER];
} ReplayInput;

static void replay_transfer(ReplayInput *input, bool fifo, bool write, uint32_t address,
                            uint8_t *bytes, size_t size)
{
    uint32_t header[4];
    if (size > sizeof(input->payload) ||
        fread(header, sizeof(header), 1, input->file) != 1 ||
        header[0] != 1u + fifo || header[1] != write ||
        header[2] != address || header[3] != size ||
        fread(input->payload, 1, size, input->file) != size ||
        (write && memcmp(bytes, input->payload, size))) {
        fprintf(stderr, "[GP-REPLAY] frame %u transfer %u: %s %s at 0x%x (%zu bytes) diverged\n",
                input->frame, input->transfers, fifo ? "FIFO" : "scratch",
                write ? "write" : "read", address, size);
        exit(EXIT_FAILURE);
    }
    if (!write)
        memcpy(bytes, input->payload, size);
    ++input->transfers;
}

static void replay_scratch(void *opaque, uint8_t *bytes, uint32_t address, size_t size, bool write)
{
    replay_transfer(opaque, false, write, address, bytes, size);
}

static void replay_fifo(void *opaque, uint8_t *bytes, unsigned index, size_t size, bool write)
{
    replay_transfer(opaque, true, write, index, bytes, size);
}

int gp_replay_verify(const char *path, bool sequential)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        perror(path);
        return EXIT_FAILURE;
    }
    ReplayInput *input = calloc(1, sizeof(*input));
    DSPState *expected = calloc(1, sizeof(*expected));
    DSPState *next = sequential ? calloc(1, sizeof(*next)) : NULL;
    if (!input || !expected || (sequential && !next)) {
        fputs("[GP-REPLAY] out of memory\n", stderr);
        exit(EXIT_FAILURE);
    }
    input->file = file;
    DSPState *dsp = dsp_init(input, replay_scratch, replay_fifo, true);
    uint32_t header[3], previous_program[DSP_PRAM_SIZE];
    unsigned program_changes = 0, program_changes_in_frame = 0;
    unsigned cycle_mismatches = 0, budget_mismatches = 0;
    unsigned state_mismatches = 0, mixbuffer_mismatches = 0;
    uint64_t cycles = 0;
#ifdef GP_REPLAY_PROFILE
    LARGE_INTEGER host_frequency;
    QueryPerformanceFrequency(&host_frequency);
    uint64_t run_ticks = 0;
#endif
#ifdef GP_REPLAY_WITH_JIT
    const char *error = "could not initialize DSP56300";
    GpJit *jit = gp_jit_create(dsp);
    if (!jit)
        goto failed;
    error = "invalid header";
#else
    const char *error = "invalid header";
#endif
    if (fread(header, sizeof(header), 1, file) != 1 ||
        header[0] != GP_REPLAY_MAGIC || !header[2] || header[2] > GP_REPLAY_MAX_FRAMES)
        goto failed;
    input->frame = header[1];
    for (uint32_t i = 0; i < header[2]; ++i, ++input->frame) {
        uint32_t mode, end;
        error = "invalid input state";
        DSPState *recorded = i && sequential ? next : dsp;
        if (fread(&mode, sizeof(mode), 1, file) != 1 || mode > 1 ||
            !state_io(file, recorded, true) || recorded->core.pc >= DSP_PRAM_SIZE)
            goto failed;
        if (recorded != dsp) {
            /* Match the host writes at the GP boundary. Changes elsewhere
             * require a fuller recording and must not hide a divergence. */
            memcpy(dsp->core.mixbuffer, recorded->core.mixbuffer, sizeof(dsp->core.mixbuffer));
            dsp_start_frame(dsp);
            dsp_set_halt_requested(dsp, false);
            dsp_set_cycle_count(dsp, 0);
            const char *boundary = state_difference(dsp, recorded);
            if (boundary) {
                fprintf(stderr, "[GP-REPLAY] unexpected change between blocks in %s\n", boundary);
                goto failed;
            }
        }
        if (i && memcmp(previous_program, dsp->core.pram, sizeof(previous_program)))
            ++program_changes;
        memcpy(previous_program, dsp->core.pram, sizeof(previous_program));
#ifdef GP_REPLAY_PROFILE
        LARGE_INTEGER start, end_ticks;
        QueryPerformanceCounter(&start);
#endif
#ifdef GP_REPLAY_WITH_JIT
        if (!gp_jit_run_frame(jit, mode != 0)) {
            error = "JIT GP frame cycle limit reached";
            goto failed;
        }
#else
        do {
            dsp_run(dsp, 1000);
            if (dsp_get_cycle_count(dsp) > 1000000) {
                error = "GP frame cycle limit reached";
                goto failed;
            }
        } while (mode && !dsp_get_halt_requested(dsp));
#endif
#ifdef GP_REPLAY_PROFILE
        QueryPerformanceCounter(&end_ticks);
        run_ticks += end_ticks.QuadPart - start.QuadPart;
#endif
        error = "missing end of transfers or output state";
        if (fread(&end, sizeof(end), 1, file) != 1 || end ||
            !state_io(file, expected, true))
            goto failed;
#ifdef GP_REPLAY_WITH_JIT
        /* Compare output and architecture across the whole recording even
         * when the engine's timing disagrees. Timing mismatches still fail. */
        cycle_mismatches += expected->core.cycle_count != dsp->core.cycle_count;
        budget_mismatches += expected->save_cycles != dsp->save_cycles;
        if (cycle_mismatches + budget_mismatches && i == 0)
            fprintf(stderr, "[GP-JIT] first frame cycles=%u/%u budget=%d/%d (JIT/interpreter)\n",
                    dsp->core.cycle_count, expected->core.cycle_count,
                    dsp->save_cycles, expected->save_cycles);
        expected->core.cycle_count = dsp->core.cycle_count;
        expected->save_cycles = dsp->save_cycles;
        expected->core.instr_cycle = dsp->core.instr_cycle;
        mixbuffer_mismatches += memcmp(dsp->core.mixbuffer, expected->core.mixbuffer,
                                       sizeof(dsp->core.mixbuffer)) != 0;
        const char *difference = state_difference(dsp, expected);
        if (difference) {
            if (!state_mismatches) {
                fprintf(stderr, "[GP-JIT] frame %u: first state mismatch in %s (PC %04x/%04x)\n",
                        input->frame, difference, dsp->core.pc, expected->core.pc);
                report_stack_difference(&dsp->core, &expected->core);
            }
            ++state_mismatches;
        }
#else
        error = state_difference(dsp, expected);
        if (error)
            goto failed;
#endif
        if (memcmp(previous_program, dsp->core.pram, sizeof(previous_program)))
            ++program_changes_in_frame;
        memcpy(previous_program, dsp->core.pram, sizeof(previous_program));
        cycles += dsp_get_cycle_count(dsp);
    }
    error = "unexpected data after last frame";
    if (fgetc(file) != EOF || ferror(file))
        goto failed;
    printf("{\"start_gp_frame\":%u,\"frames\":%u,\"dma_transfers\":%u,"
           "\"gp_cycles\":%llu,\"pram_changes_between_frames\":%u,"
           "\"pram_changes_within_frames\":%u,\"cycle_mismatches\":%u,"
           "\"cycle_budget_mismatches\":%u,\"state_mismatches\":%u,"
           "\"mixbuffer_mismatches\":%u,\"sequential\":%s",
           header[1], header[2], input->transfers, (unsigned long long)cycles,
           program_changes, program_changes_in_frame, cycle_mismatches, budget_mismatches,
           state_mismatches, mixbuffer_mismatches, sequential ? "true" : "false");
#ifdef GP_REPLAY_PROFILE
    printf(",\"windows_run_ms\":%.6f", 1000. * run_ticks / host_frequency.QuadPart);
#endif
    puts("}");
    error = NULL;

failed:
    if (error)
        fprintf(stderr, "[GP-REPLAY] frame %u: %s (PC %04x/%04x, cycles %u/%u, budget %d/%d)\n",
                input->frame, error, dsp->core.pc, expected->core.pc, dsp->core.cycle_count,
                expected->core.cycle_count, dsp->save_cycles, expected->save_cycles);
#ifdef GP_REPLAY_WITH_JIT
    gp_jit_destroy(jit);
#endif
    dsp_destroy(dsp);
    free(next);
    free(expected);
    free(input);
    fclose(file);
    return error || cycle_mismatches || budget_mismatches || state_mismatches ?
           EXIT_FAILURE : EXIT_SUCCESS;
}
