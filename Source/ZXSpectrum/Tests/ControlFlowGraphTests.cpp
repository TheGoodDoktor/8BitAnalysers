// Golden tests for Phase 0 control-flow-graph reconstruction.
//
// These build small, hand-assembled Z80 snippets into RAM, run the analyser's
// disassembly pass (so FCodeInfo + OperandAddress are populated exactly as in a real
// project), then assert the reconstructed CFG block/edge structure. The snippets mirror
// the two patterns called out in Docs/Phase0_CFG_Design.md:
//   1. a DJNZ counted loop with conditional branches (cf. UpdateSentryGun);
//   2. an overlapping fall-through entry-point chain (cf. AddAToHL* at $AEE3/4/5).
//
// Requires the test build (set with_tests true in Source/ZXSpectrum/CMakeLists.txt).

#include "../SpectrumEmu.h"

#include "CodeAnalyser/CodeAnalyser.h"
#include "CodeAnalyser/FunctionAnalyser.h"
#include "CodeAnalyser/Recompiler/ControlFlowGraph.h"
#include "CodeAnalyser/Recompiler/CppExporter.h"

#include <imgui.h>
#include <gtest/gtest.h>

namespace
{
	const FBasicBlock* GetBlock(FControlFlowGraph& cfg, FCodeAnalysisState& state, uint16_t physAddr)
	{
		return cfg.GetBlockStartingAt(state.AddressRefFromPhysicalAddress(physAddr));
	}

	bool HasSuccessor(const FBasicBlock* pBlock, EEdgeType type, uint16_t toPhys)
	{
		if (pBlock == nullptr)
			return false;
		for (const FFlowEdge& edge : pBlock->Successors)
			if (edge.Type == type && edge.To.Address == toPhys)
				return true;
		return false;
	}

	bool HasPredecessor(const FBasicBlock* pBlock, uint16_t fromPhys)
	{
		if (pBlock == nullptr)
			return false;
		for (const FAddressRef& pred : pBlock->Predecessors)
			if (pred.Address == fromPhys)
				return true;
		return false;
	}
}

class FCFGTest : public ::testing::Test
{
protected:
	void SetUp() override
	{
		// FEmuBase::Init touches ImGui (font loading, io config); the real app creates the
		// context in the GLFW main loop, which the headless test harness never runs.
		ImGui::CreateContext();

		FSpectrumLaunchConfig config;
		config.SpecificGame = "ROM";	// don't load the last game
		pEmu = new FSpectrumEmu;
		pEmu->Init(config);
	}

	void TearDown() override
	{
		pEmu->Shutdown();
		delete pEmu;
		pEmu = nullptr;
		ImGui::DestroyContext();
	}

	// Write bytes to RAM and run linear disassembly so each instruction gets an FCodeInfo
	// with ByteSize and (for branches/calls) a resolved OperandAddress.
	void WriteAndAnalyse(uint16_t start, const uint8_t* pBytes, size_t count)
	{
		FCodeAnalysisState& state = pEmu->GetCodeAnalysis();

		for (size_t i = 0; i < count; i++)
			pEmu->WriteByte((uint16_t)(start + i), pBytes[i]);

		// the analysis state must observe the same bytes we wrote
		for (size_t i = 0; i < count; i++)
			ASSERT_EQ(state.ReadByte((uint16_t)(start + i)), pBytes[i]);

		const uint16_t end = (uint16_t)(start + count);
		uint16_t pc = start;
		while (pc < end)
		{
			const uint16_t next = WriteCodeInfoForAddress(state, pc);
			if (next <= pc)
				break;
			pc = next;
		}
	}

	FSpectrumEmu* pEmu = nullptr;
};

// Pattern 1: counted loop + conditional return + unconditional jump.
//
//   8000  LD B,5        06 05
//   8002  DEC A         3D            <- DJNZ target (loop head)
//   8003  DJNZ 8002     10 FD
//   8005  RET Z         C8            <- conditional return (falls through)
//   8006  JP 8000       C3 00 80
TEST_F(FCFGTest, DjnzLoopAndBranches)
{
	const uint16_t kStart = 0x8000;
	const uint8_t code[] = { 0x06, 0x05, 0x3D, 0x10, 0xFD, 0xC8, 0xC3, 0x00, 0x80 };
	WriteAndAnalyse(kStart, code, sizeof(code));

	FCodeAnalysisState& state = pEmu->GetCodeAnalysis();
	FControlFlowGraph cfg;
	ASSERT_TRUE(BuildCFGForAddressRange(state,
		state.AddressRefFromPhysicalAddress(0x8000),
		state.AddressRefFromPhysicalAddress(0x8008), cfg));

	EXPECT_EQ(cfg.Blocks.size(), 4u);
	EXPECT_TRUE(cfg.UnresolvedEdges.empty());

	const FBasicBlock* pEntry = GetBlock(cfg, state, 0x8000);	// LD B,5
	const FBasicBlock* pLoop  = GetBlock(cfg, state, 0x8002);	// DEC A / DJNZ
	const FBasicBlock* pRet   = GetBlock(cfg, state, 0x8005);	// RET Z
	const FBasicBlock* pJump  = GetBlock(cfg, state, 0x8006);	// JP 8000
	ASSERT_NE(pEntry, nullptr);
	ASSERT_NE(pLoop, nullptr);
	ASSERT_NE(pRet, nullptr);
	ASSERT_NE(pJump, nullptr);

	// Entry block falls through into the loop head (8002 is a leader = DJNZ target).
	EXPECT_EQ(pEntry->Terminator, EBlockTerminator::FallThrough);
	EXPECT_TRUE(HasSuccessor(pEntry, EEdgeType::FallThrough, 0x8002));

	// Loop block: conditional DJNZ -> back-edge to 8002, fall-through to 8005.
	EXPECT_EQ(pLoop->Terminator, EBlockTerminator::CondBranch);
	EXPECT_TRUE(HasSuccessor(pLoop, EEdgeType::Branch, 0x8002));
	EXPECT_TRUE(HasSuccessor(pLoop, EEdgeType::FallThrough, 0x8005));
	EXPECT_TRUE(HasPredecessor(pLoop, 0x8000));	// from entry fall-through
	EXPECT_TRUE(HasPredecessor(pLoop, 0x8002));	// self back-edge

	// Conditional RET: ends the block but still falls through to 8006.
	EXPECT_EQ(pRet->Terminator, EBlockTerminator::Return);
	EXPECT_TRUE(HasSuccessor(pRet, EEdgeType::FallThrough, 0x8006));

	// Unconditional JP back to the entry.
	EXPECT_EQ(pJump->Terminator, EBlockTerminator::UncondBranch);
	EXPECT_TRUE(HasSuccessor(pJump, EEdgeType::Jump, 0x8000));
	EXPECT_TRUE(HasPredecessor(pEntry, 0x8006));
}

// Pattern 2: three entry points falling through into a shared tail.
//
//   9000  ADD A,A   87   <- entry
//   9001  ADD A,A   87   <- entry
//   9002  ADD A,L   85   <- entry; shared tail begins here
//   9003  LD L,A    6F
//   9004  RET       C9
TEST_F(FCFGTest, FallThroughEntryChain)
{
	const uint16_t kStart = 0x9000;
	const uint8_t code[] = { 0x87, 0x87, 0x85, 0x6F, 0xC9 };
	WriteAndAnalyse(kStart, code, sizeof(code));

	FCodeAnalysisState& state = pEmu->GetCodeAnalysis();
	ASSERT_NE(state.pFunctions, nullptr);

	// Register the three overlapping entry points as functions so they become leaders.
	for (uint16_t addr = 0x9000; addr <= 0x9002; addr++)
	{
		FFunctionInfo fn;
		fn.StartAddress = state.AddressRefFromPhysicalAddress(addr);
		fn.EndAddress = fn.StartAddress;
		state.pFunctions->AddFunction(fn);
	}

	FControlFlowGraph cfg;
	ASSERT_TRUE(BuildCFGForAddressRange(state,
		state.AddressRefFromPhysicalAddress(0x9000),
		state.AddressRefFromPhysicalAddress(0x9004), cfg));

	EXPECT_EQ(cfg.Blocks.size(), 3u);
	EXPECT_TRUE(cfg.UnresolvedEdges.empty());

	const FBasicBlock* pE0 = GetBlock(cfg, state, 0x9000);
	const FBasicBlock* pE1 = GetBlock(cfg, state, 0x9001);
	const FBasicBlock* pTail = GetBlock(cfg, state, 0x9002);	// shared tail (9002..9004)
	ASSERT_NE(pE0, nullptr);
	ASSERT_NE(pE1, nullptr);
	ASSERT_NE(pTail, nullptr);

	// All three starts are entry points.
	EXPECT_TRUE(pE0->bIsEntry);
	EXPECT_TRUE(pE1->bIsEntry);
	EXPECT_TRUE(pTail->bIsEntry);

	// Fall-through chain 9000 -> 9001 -> 9002.
	EXPECT_TRUE(HasSuccessor(pE0, EEdgeType::FallThrough, 0x9001));
	EXPECT_TRUE(HasSuccessor(pE1, EEdgeType::FallThrough, 0x9002));
	EXPECT_TRUE(HasPredecessor(pE1, 0x9000));
	EXPECT_TRUE(HasPredecessor(pTail, 0x9001));

	// Shared tail ends in an unconditional RET (no flow successor).
	EXPECT_EQ(pTail->Terminator, EBlockTerminator::Return);
	EXPECT_EQ(pTail->EndAddress.Address, 0x9004);
	EXPECT_FALSE(HasSuccessor(pTail, EEdgeType::FallThrough, 0x9005));
}

// Phase 1: the emitted C for the DJNZ-loop snippet contains the expected semantics.
TEST_F(FCFGTest, EmitsCForDjnzLoop)
{
	const uint8_t code[] = { 0x06, 0x05, 0x3D, 0x10, 0xFD, 0xC8, 0xC3, 0x00, 0x80 };
	WriteAndAnalyse(0x8000, code, sizeof(code));

	FCppExporter exporter;
	std::string out;
	ASSERT_TRUE(exporter.Init(&out, pEmu));
	exporter.SetTargetLanguageC(true);
	exporter.SetOutputToHeader();
	exporter.AddHeader();
	ASSERT_TRUE(exporter.ExportProgram(0x8000, 0x8008));
	exporter.Finish();

	auto contains = [&](const char* s) { return out.find(s) != std::string::npos; };

	EXPECT_TRUE(contains("static inline void z80_add8"));		// flag/ALU runtime emitted
	EXPECT_TRUE(contains("Z80_CF=1<<0"));						// flag constants
	// 0x8000 is the JP target of "JP 8000", so the analyser auto-labels it "label_8000"
	// and the emitted block function takes that name (not the address-based "L_8000").
	EXPECT_TRUE(contains("static void label_8000(Z80CpuState* cpu)"));	// per-block function
	EXPECT_TRUE(contains("void z80_run(Z80CpuState* cpu)"));		// PC-dispatch engine
	EXPECT_TRUE(contains("cpu->B = 0x05;"));					// LD B,5 (immediate baked in)
	EXPECT_TRUE(contains("z80_dec8(cpu, cpu->A)"));				// DEC A via flag-correct helper
	EXPECT_TRUE(contains("--cpu->B != 0"));						// DJNZ decrement-and-test
	EXPECT_TRUE(contains("cpu->PC = 0x8002; return;"));			// DJNZ back-edge to loop head
	EXPECT_TRUE(contains("cpu->F & Z80_ZF"));					// RET Z condition
	EXPECT_TRUE(contains("cpu->PC = z80_pop16(cpu); return;"));	// RET (taken)
	EXPECT_TRUE(contains("cpu->PC = 0x8000; return;"));			// JP 8000
}

// The C++ target differs from C only in the header set and struct declaration; the
// translated code is identical (pointer access in both, for a uniform block-fn type).
TEST_F(FCFGTest, CppTargetUsesCppHeaders)
{
	const uint8_t code[] = { 0x06, 0x05, 0x3D, 0xC9 };	// LD B,5; DEC A; RET
	WriteAndAnalyse(0x8400, code, sizeof(code));

	FCppExporter exporter;
	std::string out;
	ASSERT_TRUE(exporter.Init(&out, pEmu));
	exporter.SetTargetLanguageC(false);	// C++
	exporter.SetOutputToHeader();
	exporter.AddHeader();
	ASSERT_TRUE(exporter.ExportProgram(0x8400, 0x8403));
	exporter.Finish();

	auto contains = [&](const char* s) { return out.find(s) != std::string::npos; };

	EXPECT_TRUE(contains("#include <cstdint>"));			// C++ header
	EXPECT_TRUE(contains("struct Z80CpuState\n{"));			// struct (not typedef)
	EXPECT_TRUE(contains("cpu->B = 0x05;"));				// pointer access in both targets
	EXPECT_FALSE(contains("#include <stdint.h>"));			// not the C header
}

// Phase 1 (broadened): 16-bit loads/ALU, stack ops, memory loads, rotates, EX, I/O.
TEST_F(FCFGTest, EmitsCForMainPageOps)
{
	const uint8_t code[] = {
		0x21, 0x00, 0x40,	// LD HL,0x4000
		0x01, 0x34, 0x12,	// LD BC,0x1234
		0x09,				// ADD HL,BC
		0x23,				// INC HL
		0xE5,				// PUSH HL
		0xD1,				// POP DE
		0x32, 0x00, 0x50,	// LD (0x5000),A
		0x07,				// RLCA
		0xEB,				// EX DE,HL
		0xD3, 0xFE,			// OUT (0xFE),A
		0xC9,				// RET
	};
	WriteAndAnalyse(0x8200, code, sizeof(code));

	FCppExporter exporter;
	std::string out;
	ASSERT_TRUE(exporter.Init(&out, pEmu));
	exporter.SetTargetLanguageC(true);
	exporter.SetOutputToHeader();
	exporter.AddHeader();
	ASSERT_TRUE(exporter.ExportProgram(0x8200, 0x8211));
	exporter.Finish();

	auto contains = [&](const char* s) { return out.find(s) != std::string::npos; };

	EXPECT_TRUE(contains("z80_set_hl(cpu, 0x4000);"));					// LD HL,nn
	EXPECT_TRUE(contains("z80_set_bc(cpu, 0x1234);"));					// LD BC,nn
	EXPECT_TRUE(contains("z80_add16(cpu, z80_bc(cpu));"));				// ADD HL,BC
	EXPECT_TRUE(contains("z80_set_hl(cpu, z80_hl(cpu) + 1);"));			// INC HL
	EXPECT_TRUE(contains("cpu->SP -= 2; Write8(cpu, cpu->SP+1, cpu->H);"));	// PUSH HL
	EXPECT_TRUE(contains("cpu->E = Read8(cpu, cpu->SP);"));				// POP DE
	EXPECT_TRUE(contains("Write8(cpu, 0x5000, cpu->A);"));				// LD (nn),A
	EXPECT_TRUE(contains("z80_rlca(cpu);"));							// RLCA
	EXPECT_TRUE(contains("z80_ex_de_hl(cpu);"));						// EX DE,HL
	EXPECT_TRUE(contains("Out(cpu, (cpu->A<<8)|0xFE, cpu->A);"));		// OUT (n),A
	// runtime helpers for the new ops are emitted
	EXPECT_TRUE(contains("static inline void z80_add16"));
}

// Phase 1 (CB page): rotates/shifts, BIT/RES/SET, including (HL) read-modify-write.
TEST_F(FCFGTest, EmitsCForCbPage)
{
	const uint8_t code[] = {
		0xCB, 0x00,	// RLC B
		0xCB, 0x16,	// RL (HL)
		0xCB, 0x7E,	// BIT 7,(HL)
		0xCB, 0xC7,	// SET 0,A
		0xCB, 0x9F,	// RES 3,A
		0xC9,		// RET
	};
	WriteAndAnalyse(0x8300, code, sizeof(code));

	FCppExporter exporter;
	std::string out;
	ASSERT_TRUE(exporter.Init(&out, pEmu));
	exporter.SetTargetLanguageC(true);
	exporter.SetOutputToHeader();
	exporter.AddHeader();
	ASSERT_TRUE(exporter.ExportProgram(0x8300, 0x830A));
	exporter.Finish();

	auto contains = [&](const char* s) { return out.find(s) != std::string::npos; };

	EXPECT_TRUE(contains("cpu->B = z80_rlc(cpu, cpu->B);"));							// RLC B
	EXPECT_TRUE(contains("z80_rl(cpu, Read8(cpu, (cpu->H<<8)|cpu->L))"));			// RL (HL)
	EXPECT_TRUE(contains("z80_bit(cpu, Read8(cpu, (cpu->H<<8)|cpu->L), 7);"));		// BIT 7,(HL)
	EXPECT_TRUE(contains("cpu->A |= 0x01;"));										// SET 0,A
	EXPECT_TRUE(contains("cpu->A &= 0xF7;"));										// RES 3,A
	EXPECT_TRUE(contains("static inline uint8_t z80_rlc"));							// CB helpers emitted
	EXPECT_TRUE(contains("static inline void z80_bit"));
}

// Phase 1 (harness): with bEmitHarness the output is a self-contained runnable program.
TEST_F(FCFGTest, EmitsRunnableHarness)
{
	const uint8_t code[] = { 0x86, 0x23, 0x10, 0xFC, 0xC9 };	// loop: ADD A,(HL); INC HL; DJNZ loop; RET
	WriteAndAnalyse(0x9000, code, sizeof(code));

	FCppExporter exporter;
	std::string out;
	ASSERT_TRUE(exporter.Init(&out, pEmu));
	exporter.SetTargetLanguageC(true);
	exporter.SetEmitHarness(true);
	exporter.SetOutputToHeader();
	exporter.AddHeader();
	ASSERT_TRUE(exporter.ExportProgram(0x9000, 0x9004));
	exporter.Finish();

	auto contains = [&](const char* s) { return out.find(s) != std::string::npos; };

	EXPECT_TRUE(contains("static uint8_t g_Z80Mem[0x10000];"));					// flat memory
	EXPECT_TRUE(contains("uint8_t Read8 (Z80CpuState* cpu, uint16_t addr){"));	// hook definitions
	EXPECT_TRUE(contains("void    Write8(Z80CpuState* cpu, uint16_t addr, uint8_t val){"));
	// 0x9000 is the DJNZ loop-back target, so it's auto-labelled "label_9000".
	EXPECT_TRUE(contains("static void label_9000(Z80CpuState* cpu)"));			// per-block function
	EXPECT_TRUE(contains("void z80_call(Z80CpuState* cpu, uint16_t entry)"));	// engine entry
	EXPECT_TRUE(contains("z80_add8(cpu, Read8(cpu, (cpu->H<<8)|cpu->L))"));		// ADD A,(HL)
}

// PC-dispatch: CALL/RET become push/pop + PC sets, and the callee is its own dispatch entry.
TEST_F(FCFGTest, EmitsCForCall)
{
	const uint8_t code[] = {
		0xCD, 0x04, 0x90,	// 9000: CALL 0x9004
		0xC9,				// 9003: RET
		0xC6, 0x05,			// 9004: ADD A,0x05  (callee)
		0xC9,				// 9006: RET
	};
	WriteAndAnalyse(0x9000, code, sizeof(code));

	FCppExporter exporter;
	std::string out;
	ASSERT_TRUE(exporter.Init(&out, pEmu));
	exporter.SetTargetLanguageC(true);
	exporter.SetOutputToHeader();
	exporter.AddHeader();
	ASSERT_TRUE(exporter.ExportProgram(0x9000, 0x9006));
	exporter.Finish();

	auto contains = [&](const char* s) { return out.find(s) != std::string::npos; };

	EXPECT_TRUE(contains("z80_push16(cpu, 0x9003); cpu->PC = 0x9004; return;"));	// CALL: push ret, jump
	EXPECT_TRUE(contains("cpu->PC = z80_pop16(cpu); return;"));					// RET: pop
	EXPECT_TRUE(contains("z80_add8(cpu, 0x05);"));								// callee body
	// 0x9004 is a CALL target, so the analyser auto-labels it "function_9004" and both the
	// dispatch entry and the block function take that name (not the address-based "L_9004").
	EXPECT_TRUE(contains("case 0x9004: return function_9004;"));					// callee is a dispatch entry
	EXPECT_TRUE(contains("static void function_9004(Z80CpuState* cpu)"));
}

// A user-supplied routine name (an analyser label) flows through to the emitted C function
// name - for the entry block, for the callee, and consistently in the dispatcher. Names that
// aren't valid C identifiers are sanitised.
TEST_F(FCFGTest, UsesAnalyserLabelNamesForFunctions)
{
	const uint8_t code[] = {
		0xCD, 0x04, 0x95,	// 9500: CALL 0x9504
		0xC9,				// 9503: RET
		0xC6, 0x05,			// 9504: ADD A,0x05  (callee)
		0xC9,				// 9506: RET
	};
	WriteAndAnalyse(0x9500, code, sizeof(code));

	FCodeAnalysisState& state = pEmu->GetCodeAnalysis();
	// Name the entry and the callee. The callee name contains characters that are illegal in
	// a C identifier ('!' and space) to exercise sanitisation -> "Draw_Sprite_".
	AddLabel(state, state.AddressRefFromPhysicalAddress(0x9500), "MainLoop", ELabelType::Function);
	AddLabel(state, state.AddressRefFromPhysicalAddress(0x9504), "Draw Sprite!", ELabelType::Function);

	FCppExporter exporter;
	std::string out;
	ASSERT_TRUE(exporter.Init(&out, pEmu));
	exporter.SetTargetLanguageC(true);
	exporter.SetOutputToHeader();
	exporter.AddHeader();
	ASSERT_TRUE(exporter.ExportProgram(0x9500, 0x9506));
	exporter.Finish();

	auto contains = [&](const char* s) { return out.find(s) != std::string::npos; };

	EXPECT_TRUE(contains("static void MainLoop(Z80CpuState* cpu)"));		// entry uses its label
	EXPECT_TRUE(contains("static void Draw_Sprite_(Z80CpuState* cpu)"));	// callee, sanitised
	EXPECT_TRUE(contains("case 0x9500: return MainLoop;"));				// dispatcher agrees
	EXPECT_TRUE(contains("case 0x9504: return Draw_Sprite_;"));
	EXPECT_TRUE(contains("//   0x9500  MainLoop"));						// entry-point comment too
	// No address-based fallback names for these labelled blocks.
	EXPECT_FALSE(contains("L_9500"));
	EXPECT_FALSE(contains("function_9504"));
}

// Provenance comments must show real disassembly even when FCodeInfo::Text isn't cached.
// Text is generated lazily (by the UI/search passes) and is NOT serialised, so a freshly
// loaded project has empty Text - which previously made every emitted line read
// "<no disassembly>". The exporter now generates + expands it on demand.
TEST_F(FCFGTest, EmitsDisassemblyCommentsWhenTextNotCached)
{
	const uint8_t code[] = {
		0x3E, 0x2A,			// 9600: LD A,0x2A
		0x06, 0x08,			// 9602: LD B,8
		0x80,				// 9604: ADD A,B
		0xC9,				// 9605: RET
	};
	WriteAndAnalyse(0x9600, code, sizeof(code));

	// Simulate a freshly-loaded project: drop the lazily-generated disassembly text so the
	// exporter has to regenerate it (this is the state the bug manifested in).
	FCodeAnalysisState& state = pEmu->GetCodeAnalysis();
	for (uint16_t a = 0x9600; a <= 0x9605; a++)
	{
		FCodeInfo* pCodeInfo = state.GetCodeInfoForAddress(state.AddressRefFromPhysicalAddress(a));
		if (pCodeInfo != nullptr)
			pCodeInfo->Text.clear();
	}

	FCppExporter exporter;
	std::string out;
	ASSERT_TRUE(exporter.Init(&out, pEmu));
	exporter.SetTargetLanguageC(true);
	exporter.SetOutputToHeader();
	exporter.AddHeader();
	ASSERT_TRUE(exporter.ExportProgram(0x9600, 0x9605));
	exporter.Finish();

	auto contains = [&](const char* s) { return out.find(s) != std::string::npos; };

	EXPECT_FALSE(contains("<no disassembly>"));		// the bug: every line said this
	EXPECT_FALSE(contains("#REG:"));				// markup must be expanded, not raw
	EXPECT_TRUE(contains("// 9600: LD"));			// real mnemonics in the provenance comments
	EXPECT_TRUE(contains("// 9604: ADD"));
	EXPECT_TRUE(contains("// 9605: RET"));
}
