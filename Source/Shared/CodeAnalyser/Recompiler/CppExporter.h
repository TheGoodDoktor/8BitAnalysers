#pragma once

// Phase 1 (skeleton) - C / C++ recompilation backend.
//
// FCppExporter is a sibling of FASMExporter: it reuses the base class's Init/Output/
// Finish/data-emission plumbing, but instead of emitting assembly it emits a faithful
// ("Tier A") translation driven by the Phase 0 control-flow graph.
//
// Output language is selectable (see FRecompilerConfig): C99 (the default) or C++. The
// translation model is a PC-dispatch engine: each basic block becomes a function, a
// dispatcher loop (z80_run) invokes blocks keyed on cpu->PC, and control transfers set PC
// and return; CALL/RET push/pop the return PC on the Z80 stack. C and C++ output differ
// only in the header set and the struct declaration.
//
// What IS implemented here: the structural scaffolding - CPU-state struct + memory
// runtime declarations, per-block functions with goto/return/dispatch control flow,
// call emission, and the entry-point wiring derived from the CFG.
//
// What is deliberately a STUB (marked TODO): the per-opcode semantics (EmitInstruction),
// which is the bulk of the work and the subject of the next milestone. See
// Docs/CppRecompilationProposal.md (section 4.2) and Docs/Phase0_CFG_Design.md.

#include <map>
#include <string>

#include "CodeAnalyser/AssemblerExport.h"
#include "ControlFlowGraph.h"

// Output configuration for the recompiler backend.
struct FRecompilerConfig
{
	bool	bEmitC = true;			// true = C99, false = C++
	bool	bEmitHarness = false;	// also emit a self-contained runtime (memory/IO/dispatch)
};

class FCppExporter : public FASMExporter
{
public:
	// Emit a complete translation unit for the inclusive physical range.
	bool	ExportProgram(uint16_t startAddr, uint16_t endAddr);

	void	SetTargetLanguageC(bool bEmitC) { RecompilerConfig.bEmitC = bEmitC; }
	void	SetEmitHarness(bool bEmit) { RecompilerConfig.bEmitHarness = bEmit; }

	// Emits the runtime preamble (CPU state struct + memory/IO hook declarations).
	// Called via the base-class header mechanism (SetOutputToHeader + AddHeader).
	void	AddHeader(void) override;

private:
	void	EmitCpuStateStruct(void);
	void	EmitRuntimeDeclarations(void);
	void	EmitRuntimeHelpers(void);	// inline Z80 flag/ALU primitives (mirrors chips z80.h)
	void	EmitEntryPointDeclarations(void);
	void	EmitDispatcher(void);		// Z80BlockFn typedef + z80_lookup/z80_run/z80_call
	void	EmitHarness(void);			// self-contained memory/IO definitions

	void	EmitBasicBlock(const FBasicBlock& block);
	// Emits one instruction's comment + semantics. Control-flow instructions emit no inline
	// transfer (EmitTerminator handles that); ordinary instructions emit their semantics.
	void	EmitInstruction(FAddressRef addr);
	void	EmitInstructionSemanticsZ80(FAddressRef addr);	// Phase 1 opcode subset
	void	EmitInstructionSemanticsZ80_ED(FAddressRef addr);	// ED-prefixed (slice 7)
	void	EmitInstructionSemanticsZ80_DDFD(FAddressRef addr, bool bIY);	// DD/FD (slice 8)
	void	EmitTerminator(const FBasicBlock& block);

	// C boolean expression for the condition of a conditional Z80 instruction at addr
	// (JR/JP/CALL/RET cc, and DJNZ which also decrements B). Empty if unconditional.
	std::string	ConditionExpr(FAddressRef addr);

	// The C function name for the block starting at addr. Uses the analyser's label for that
	// address when one exists (so a routine named "UpdateSentryGun" becomes a function of that
	// name, and auto-generated targets become "function_AE5C"/"label_AE5C"), falling back to
	// "L_AE5C" for unlabelled block starts. Names are sanitised to valid C identifiers and made
	// unique - see BuildBlockNames. Consulted by both the function definition and the dispatcher
	// so they always agree.
	std::string	BlockLabel(FAddressRef addr) const;
	std::string	FunctionName(FAddressRef addr) const;	// label name or "func_AE5C"
	std::string	DisassemblyText(FAddressRef addr);		// best-effort mnemonic for comments

	// Assign every CFG block-start a unique, valid-C-identifier function name (from the
	// analyser label where present). Must run after the CFG is built and before emission.
	void	BuildBlockNames(void);

	// In the PC-dispatch model every block is a function reached through a single
	// function-pointer type, so block bodies take Z80CpuState* in both targets (pointer
	// access throughout). The C vs C++ difference is now only headers + the struct decl.
	const char*	CpuArgDecl(void) const { return "Z80CpuState* cpu"; }
	const char*	Acc(void) const { return "cpu->"; }	// member-access prefix
	const char*	CpuPtr(void) const { return "cpu"; }	// pass-by-pointer to helpers

	FRecompilerConfig	RecompilerConfig;
	FControlFlowGraph	CFG;

	// Block-start address -> emitted C function name (populated by BuildBlockNames).
	std::map<FAddressRef, std::string>	BlockNames;
};

// Entry point mirroring ExportAssembler(): builds, emits, and finishes a file.
// bEmitC selects C99 (default) or C++ output; bEmitHarness appends a self-contained
// runtime so the file compiles and runs standalone (leaf routines).
bool	ExportCpp(class FEmuBase* pEmu, const char* pFilename, uint16_t startAddr, uint16_t endAddr, bool bEmitC = true, bool bEmitHarness = false);
