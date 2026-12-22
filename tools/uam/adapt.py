#!/usr/bin/env python3
"""Independent, exact-match edits to the pinned UAM source, not a donor patch."""
from pathlib import Path
import sys

root = Path(sys.argv[1])


def replace(relative, before, after):
    p = root / relative
    original = p.read_text(encoding="utf-8")
    if original.count(before) != 1:
        raise RuntimeError(f"UAM preimage mismatch: {p}: {before[:60]!r}")
    with p.open("w", encoding="utf-8", newline="\n") as f:
        f.write(original.replace(before, after))


iface = "source/compiler_iface"
replace(iface + ".h",
        "\tvoid OutputDksh(const char* dkshFile);\n",
        "\tvoid OutputDksh(const char* dkshFile);\n"
        "\t// Scrapcomp probe modification: bounded, caller-owned bytes (free).\n"
        "\tbool OutputDkshToMemory(void** out, size_t* outSize) const;\n")

replace(iface + ".cpp",
        "\tm_nvsh{}, m_dkph{}\n",
        "\tm_data{}, m_dataSize{}, m_nvsh{}, m_dkph{} // Scrapcomp probe: initialize borrowed constbuf\n")

replace(iface + ".cpp",
        "DekoCompiler::~DekoCompiler()\n{\n",
        """DekoCompiler::~DekoCompiler()
{
	// Scrapcomp probe modification: the CLI used to rely on process exit.
	// Program::emitBinary / emitSymbolTable hand off MALLOC/REALLOC data.
	// m_code aliases bin.code; m_data and m_tgsi belong to the GLSL program.
	free(m_info.bin.code);
	free(m_info.bin.relocData);
	free(m_info.bin.fixupData);
	free(m_info.bin.syms);

""")

replace(iface + ".cpp",
        "void DekoCompiler::OutputDksh(const char* dkshFile)\n",
        """// Scrapcomp probe modification: serialize graphics stages to bounded CPU memory.
bool DekoCompiler::OutputDkshToMemory(void** out, size_t* outSize) const
{
	if (!out || !outSize)
		return false;
	*out = nullptr;
	*outSize = 0;
	constexpr size_t cap = 256 * 1024;
	constexpr size_t controlSize = Align256(sizeof(DkshHeader) + sizeof(DkshProgramHeader));
	static_assert(s_shaderStartOffset + sizeof(NvShaderHeader) == 128, "graphics code header");
	if ((m_stage != pipeline_stage_vertex && m_stage != pipeline_stage_fragment) ||
	    !m_code || !m_codeSize || m_codeSize > cap || m_dataSize > cap ||
	    (m_dataSize && !m_data))
		return false;

	const size_t constOff = Align256(size_t{128} + m_codeSize);
	const size_t codeSize = constOff + Align256(size_t{m_dataSize});
	const size_t total = controlSize + codeSize;
	if (total > cap ||
	    (m_dataSize && (m_dkph.constbuf1_off != constOff || m_dkph.constbuf1_sz != m_dataSize)))
		return false;
	const DkshHeader hdr = {DKSH_MAGIC, sizeof(DkshHeader), controlSize,
	                        static_cast<uint32_t>(codeSize), sizeof(DkshHeader), 1};
	auto* bytes = static_cast<unsigned char*>(calloc(1, total));
	if (!bytes)
		return false;
	memcpy(bytes, &hdr, sizeof(hdr));
	memcpy(bytes + hdr.programs_off, &m_dkph, sizeof(m_dkph));
	auto* code = bytes + controlSize;
	memcpy(code + s_shaderStartOffset, &m_nvsh, sizeof(m_nvsh));
	memcpy(code + 128, m_code, m_codeSize);
	if (m_dataSize)
		memcpy(code + constOff, m_data, m_dataSize);
	*out = bytes;
	*outSize = total;
	return true;
}

void DekoCompiler::OutputDksh(const char* dkshFile)
""")

# Program::emitBinary allocates the emitter before two early returns.
# A normal parser rejection does not reach these paths.
replace("mesa-imported/codegen/nv50_ir_target.cpp",
        """   if (!binSize) {
      code = NULL;
      return false;
   }
   code = reinterpret_cast<uint32_t *>(MALLOC((binSize + 0x40) &~ 0x3F)); // fincs-edit: Add space for up to 8 padding instructions
   if (!code)
      return false;
""",
        """   if (!binSize) {
      code = NULL;
      delete emit; // Scrapcomp probe modification: release unneeded emitter.
      return false;
   }
   code = reinterpret_cast<uint32_t *>(MALLOC((binSize + 0x40) &~ 0x3F)); // fincs-edit: Add space for up to 8 padding instructions
   if (!code) {
      delete emit;
      return false;
   }
""")


# Live allocation sites and their owners, verified on the emulated target:
# st_link_shader -> independently allocated mesa parameter list,
# _mesa_uniform_attach_driver_storage -> per-uniform metadata,
# linker -> standalone gl_linked_shader and UniformHash.
replace("source/glsl_frontend.cpp",
        '#include "program/program.h"\n',
        '#include "program/program.h"\n#include "program/prog_parameter.h"\n#include "main/uniforms.h"\n')
replace("source/glsl_frontend.cpp",
        """destroy_gl_program_with_tgsi(void* p)
{
	gl_program_with_tgsi::from_ptr(p)->cleanup();
}""",
        """destroy_gl_program_with_tgsi(void* p)
{
	// Scrapcomp probe modification: Parameters is a separate malloc-owned list.
	auto* program = gl_program_with_tgsi::from_ptr(p);
	program->cleanup();
	if (program->Parameters)
		_mesa_free_parameter_list(program->Parameters);
}""")
replace("source/glsl_frontend.cpp",
        """	for (unsigned i = 0; i < MESA_SHADER_STAGES; i++) {
		if (prg->_LinkedShaders[i])
			ralloc_free(prg->_LinkedShaders[i]->Program);
	}

	delete prg->AttributeBindings;""",
        """	// Scrapcomp probe modification: detach metadata before destroying its
	// borrowed parameter data; then destroy each linked tree and program.
	if (prg->data->UniformStorage)
		for (unsigned i = 0; i < prg->data->NumUniformStorage; ++i)
			_mesa_uniform_detach_all_driver_storage(&prg->data->UniformStorage[i]);
	for (unsigned i = 0; i < MESA_SHADER_STAGES; ++i) {
		if (prg->_LinkedShaders[i])
			_mesa_delete_linked_shader(&gl_ctx, prg->_LinkedShaders[i]);
	}
	delete prg->UniformHash;

	delete prg->AttributeBindings;""")
replace("mesa-imported/glsl/standalone_scaffolding.cpp",
        """_mesa_delete_linked_shader(struct gl_context *,
                           struct gl_linked_shader *sh)
{
   ralloc_free(sh);
}""",
        """_mesa_delete_linked_shader(struct gl_context *,
                           struct gl_linked_shader *sh)
{
   // Scrapcomp probe modification: standalone linker assigns (not ralloc-parents)
   // the independently allocated NewProgram result to this linked shader.
   ralloc_free(sh->Program);
   ralloc_free(sh);
}""")
replace("mesa-imported/state_tracker/st_glsl_to_tgsi.cpp",
        """      free_glsl_to_tgsi_visitor(v);
      _mesa_reference_program(ctx, &shader->Program, NULL);
      return NULL;""",
        """      free_glsl_to_tgsi_visitor(v);
      // Scrapcomp probe modification: linked shader keeps its Program for cleanup.
      return NULL;""")
replace("mesa-imported/state_tracker/st_glsl_to_tgsi.cpp",
        """      //struct gl_program *linked_prog = // fincs-edit
         get_mesa_program_tgsi(ctx, prog, shader);""",
        """      // Scrapcomp probe modification: do not continue on a failed lowering.
      if (!get_mesa_program_tgsi(ctx, prog, shader))
         return GL_FALSE;""")

# Byte 448 of the synthetic VP DKSH was e1/e2 between repeats, the first
# schedule byte of the bundle at code+0xc0 (not control/header or constbuf).
# Intra-block scheduling/barrier selection stays unchanged. At a block
# boundary the next sched may be uninitialized, and a block entry can wait
# on all six local barriers; conservatively account for all six in this case.
replace("mesa-imported/codegen/nv50_ir_emit_gm107.cpp",
        """         int wt = getWtDepBar(next);
         if ((wt & (1 << wr)) | (wt & (1 << rd)))""",
        """         const int wt = next->bb == insn->bb ? getWtDepBar(next) : 0x3f; // Scrapcomp probe modification
         if ((wt & (1 << wr)) | (wt & (1 << rd)))""")
