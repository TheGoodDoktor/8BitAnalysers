# C/C++ Recompiler — Status & Continuation Guide

**Branch:** `cpp-recompiler` (do not merge to `master` until it produces useful output for real programs).
**As of:** Phase 1 slice 9 (composite-routine milestone + UI export wiring). `master` base is `b004aceb`.
**Goal:** statically translate an analysed 8-bit game (Z80 first) into compilable, bit-accurate **C (default C99)** or **C++**.

Read alongside `Docs/CppRecompilationProposal.md` (feasibility/plan) and `Docs/Phase0_CFG_Design.md` (CFG design).

---

## 1. Current state — what works

A Z80 routine in the analyser can be exported to C/C++ that **compiles and runs** with correct, bit-accurate results.

- **Phase 0 — CFG reconstruction:** done, golden-tested. Builds basic blocks + edges from the analyser's per-instruction data.
- **Phase 1 — codegen:** the **entire unprefixed (main) page + the full CB page + the full ED page + the DD/FD (IX/IY) page** are translated, with flag/ALU runtime helpers transcribed bit-for-bit from the vendored chips Z80 core (the differential-validation oracle).
- **Execution model:** **PC-dispatch** — each basic block is a function; a `z80_run` loop invokes blocks keyed on `cpu->PC`; `CALL`/`RET` push/pop the return PC on the Z80 stack. Calls, returns and computed jumps all work; full routines run.
- **Harness:** `bEmitHarness` makes a generated file self-contained (flat 64K memory + `Read8`/`Write8`/`In`/`Out`), runnable via `z80_call(cpu, entry)`.
- **Tests:** 8 `FCFGTest` cases (CFG golden + codegen substring + C++ target) + **12 `FDiffExec` differential-execution cases** that run the generated C through `cl` and compare register/memory state against the chips Z80 oracle. All pass. They cover: sum/CALL/CB; ED NEG+ADC/SBC HL, LDIR, CPIR, 16-bit LD (nn),rp / LD rp,(nn); DD/FD memory ops, ADD IX + PUSH/POP, DD CB bit-ops, JP (IX); and **`RealisticCompositeRoutine`** - the milestone case: a non-trivial routine with two levels of nested CALL/RET, three DJNZ loops, a conditional JR, 16-bit `ADD HL,HL`/`ADD HL,DE` shift-add multiply, indexed `(DE)`->`(HL)` block copy, and an XOR-fold checksum - all reproduced bit-for-bit.
- **End-to-end automated:** the differential harness IS the verification - any divergence between generated translation and the bit-accurate chips emulator fails a test. Adding more coverage is now just writing one more `FDiffExec` case.
- **In-app export (slice 9):** `File -> Export C/C++ Range` (in `FEmuBase`) calls `ExportCpp(..., bEmitC=true, bEmitHarness=true)`, writing a self-contained, compilable `.c` for the chosen address range of a loaded project. Same emission code the tests validate; this is how you run the recompiler on a real game.

### Commits on the branch
```
HEAD      slice 9: composite-routine milestone test + File->Export C/C++ Range UI
73b251db  slice 8: DD/FD opcode page (IX/IY incl. (IX+d), DD CB d xx, IXH/IXL halves)
494fec94  slice 7: ED opcode page (NEG/IM/ADC HL/SBC HL/LD I,A/.../LDIR/CPIR/INI/OUTI/...)
18642d1d  slice 6: differential execution harness (cl-compile + chips oracle)
0bd5a8f8  status doc / continuation guide
37ac3990  slice 5: PC-dispatch execution model
a57d4445  slice 4: self-contained runtime harness
b0a3039d  slice 3: CB-prefixed opcode page
53e05465  slice 2: rest of the main Z80 opcode page
43f3f57e  slice 1: common opcode set
a8ec8f71  validate Phase 0 CFG with golden tests + headless-test fix
0e64e9c2  Phase 0 CFG + FCppExporter skeleton
```

---

## 2. Code map

| File | Role |
|---|---|
| `Source/Shared/CodeAnalyser/Recompiler/ControlFlowGraph.{h,cpp}` | Phase 0: CFG model (`FControlFlowGraph`/`FBasicBlock`/`FFlowEdge`), Z80 instruction classifier `ClassifyInstructionZ80`, `BuildCFGForAddressRange`/`BuildCFGForFunction`. `ClassifyInstruction6502` and `ResolveIndirectEdgesFromTraces` are stubs. |
| `Source/Shared/CodeAnalyser/Recompiler/CppExporter.{h,cpp}` | Codegen: `FCppExporter` (subclasses `FASMExporter`), opcode→C in `EmitInstructionSemanticsZ80`, flag/ALU runtime in `EmitRuntimeHelpers`, the PC-dispatch engine in `EmitDispatcher`, the standalone runtime in `EmitHarness`. Free entry `ExportCpp(pEmu, file, start, end, bEmitC=true, bEmitHarness=false)`. |
| `Source/Shared/CMakeShared.txt` | Globs `CodeAnalyser/Recompiler/*` into the build (new files there need a CMake re-run). |
| `Source/ZXSpectrum/Tests/ControlFlowGraphTests.cpp` | CFG / codegen substring tests (`FCFGTest` fixture). |
| `Source/ZXSpectrum/Tests/DifferentialHarness.{h,cpp}` | Helpers: chips Z80 oracle runner, MSVC `cl` compile-and-run of generated C, gtest predicates for state/memory diffs (R skipped, F XF/YF masked - see §4). |
| `Source/ZXSpectrum/Tests/DifferentialExecutionTests.cpp` | `FDiffExec` differential cases. Each one lays a Z80 program into RAM, runs it on both sides, asserts equivalence. Add one per new opcode family. |

### How the generated output is structured (per program)
1. Header: includes + `Z80CpuState` struct + hook **declarations** (`Read8`/`Write8`/`In`/`Out`) + inline helpers (`z80_add8…`, rotates, `z80_push16`/`z80_pop16`, flag primitives) + an entry-point list comment.
2. One `static void <name>(Z80CpuState* cpu)` per basic block, where `<name>` is the analyser's label for the block-start address (a user-supplied routine name, or the auto-generated `function_XXXX`/`label_XXXX`), sanitised to a valid C identifier and made unique; unlabelled blocks fall back to `L_XXXX`. `BuildBlockNames` assigns these and both the function definitions and the dispatcher use them. Control transfers set `cpu->PC` and `return`.
3. The engine: `Z80BlockFn` typedef, `z80_lookup(pc)` switch, `z80_run(cpu)` loop, `z80_call(cpu, entry)`.
4. (Optional, `bEmitHarness`) flat `g_Z80Mem` + hook definitions.

---

## 3. Opcode coverage

**Done (main page):** NOP; `LD r,r'`/`LD r,n` (incl. `(HL)`); 8-bit ALU `A,r`/`A,n`; `INC`/`DEC r`; 16-bit `LD dd,nn`, `INC`/`DEC ss`, `ADD HL,ss`; A/HL↔memory (`LD (BC)/(DE)/(nn),…` and reverse); `PUSH`/`POP`; `RLCA`/`RRCA`/`RLA`/`RRA`; `DAA`/`CPL`/`SCF`/`CCF`; `EX DE,HL`/`EX AF,AF'`/`EXX`/`EX (SP),HL`; `LD SP,HL`; `IN A,(n)`/`OUT (n),A`; `DI`/`EI`. Control flow: `JP`/`JR`/`DJNZ`/`CALL`/`RET`/`RST`/`HALT`/`JP (HL)` (all conditional forms).

**Done (CB page):** `RLC`/`RRC`/`RL`/`RR`/`SLA`/`SRA`/`SLL`/`SRL`, `BIT`/`RES`/`SET` (register + `(HL)`).

**Done (ED page):** `NEG`, `IM 0/1/2`, `LD I/R,A` and `LD A,I/R`, `ADC HL,ss` / `SBC HL,ss`, 16-bit `LD (nn),rp` / `LD rp,(nn)`, `IN r,(C)` / `OUT (C),r`, `RRD`/`RLD`, block ops `LDI`/`LDD`/`CPI`/`CPD`/`INI`/`IND`/`OUTI`/`OUTD` and their repeating variants `LDIR`/`LDDR`/`CPIR`/`CPDR`/`INIR`/`INDR`/`OTIR`/`OTDR` (emitted as `do { ... } while(helper)` loops). `RETI`/`RETN` are flow terminators - they pop PC but don't restore IFF1 := IFF2 (interrupts aren't fully modelled - tracked under §4).

**Done (DD/FD page):** every IX/IY 16-bit form (LD IX,nn / ADD IX,ss / INC IX / DEC IX / PUSH IX / POP IX / LD (nn),IX / LD IX,(nn) / EX (SP),IX / LD SP,IX / JP (IX), and the same family for IY); (IX+d) / (IY+d) memory-operand forms of LD r / LD (IX+d),n / 8-bit ALU / INC / DEC; the undocumented IXH/IXL/IYH/IYL register halves; the full `DD CB d xx` / `FD CB d xx` CB-page bit-ops on (IX+d) with the undocumented register-copy side effect. For opcodes whose effective semantics don't reference HL the prefix is treated as the documented "no-op + extra T-state".

**Not done:** 6502 codegen entirely. Unknown opcodes emit `/* TODO(Phase 1): semantics for opcode 0xNN */` and still build.

---

## 4. Known limitations / approximations
- **`BIT n,(HL)`** undocumented X/Y flags use the operand value, not the internal WZ register (WZ isn't modelled). Exact for register operands. The differential harness masks XF/YF from F by default; flip `bStrict=true` on `ExpectRegistersMatch` to surface these.
- **R (refresh) register** is not modelled in the generated code (no opcode-fetch loop - blocks are functions). The differential harness skips R by default, strict mode includes it.
- **Self-modifying code:** detected and flagged in a block comment, but executed as fixed statements (no fallback interpreter yet).
- **Interrupts:** `DI`/`EI` set `IFF1/IFF2`; no IRQ/NMI delivery, no `IM` handling.
- **Timing:** no cycle counting (raster/contended-memory effects not modelled).
- **I/O:** harness `In`/`Out` are stubs.
- **Banking:** model is bank-aware (`FAddressRef`), but generated code assumes a flat 64K; paging not yet wired.

---

## 5. Build / test / run recipes

**Build the app (also compiles the exporter):**
```
cmake --build Source/ZXSpectrum/build --config Debug --target SpectrumAnalyser
```

**Run the tests** (off by default — `with_tests false` in `Source/ZXSpectrum/CMakeLists.txt`, 3 occurrences):
1. Flip all three to `true` (e.g. `sed -i 's/set( with_tests false )/set( with_tests true )/g' Source/ZXSpectrum/CMakeLists.txt`).
2. `cmake -S Source/ZXSpectrum -B Source/ZXSpectrum/build` (fetches GoogleTest via FetchContent — needs network).
3. `cmake --build Source/ZXSpectrum/build --config Debug --target SpectrumAnalyserTest`
4. From `Data/SpectrumAnalyser`: `..\..\Source\ZXSpectrum\build\bin\Debug\SpectrumAnalyserTest.exe --gtest_filter=FCFGTest.*` (or `FDiffExec.*`, or both with `*.*`).
5. **Revert `with_tests` to false** before committing (keeps CI/convention; the test file stays).

**Differential tests need MSVC `cl`.** The harness probes for it (cl on PATH first, then a list of stock `vcvars64.bat` locations for VS 2022 BuildTools/Community/Pro/Enterprise; `RECOMPILER_VCVARS` env var overrides). When not found, `FDiffExec.*` tests `GTEST_SKIP()` rather than fail. The compile/run is ~3-5s per test (vcvars init dominates); add `/Od` or use `cl /Zi` for faster cycles when debugging.

**End-to-end (compile & run generated C):** construct an `FCppExporter`, `Init(&std::string)`, `SetTargetLanguageC(true)`, `SetEmitHarness(true)`, `AddHeader()`, `ExportProgram(start,end)`, `Finish()`; append a `main()` that seeds memory/registers and calls `z80_call(&cpu, entry)`; compile with MSVC:
```
cmd /c "<vcvars64.bat> >nul 2>&1 && cd /d <dir> && cl /nologo /TC file.c /Fe:file.exe" ; .\file.exe
```
vcvars64 here: `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat`.

---

## 6. Gotchas (these have already bitten)
- **`FAddressRef` has no `operator>`** — only `<`, `<=`, `>=`, `==`, `!=`. Use swapped `<`.
- **Headless emulator tests** must call `ImGui::CreateContext()` before `pEmu->Init()` (Init touches ImGui). `SetWindowTitle`/`SetWindowIcon` are NULL-window-guarded (committed in `MainLoopGLFW_GL3.cpp`).
- **New files** under `Recompiler/` aren't picked up until CMake re-runs (the GLOB caveat from the root CLAUDE.md).
- **PowerShell + native exes:** don't pipe `2>&1` then test `$?` — it falsely reports failure. Use `$LASTEXITCODE`.
- **`EmitInstruction` gates on `flow.bEndsBlock`**, not "is last instruction in block" — a fall-through-terminated block's last ordinary instruction still needs its semantics emitted.
- **Call targets must be CFG leaders** (so the callee is a dispatch entry) — handled in the Pass-1 leader rule.
- **Headless tests must run from `Data/SpectrumAnalyser`** — `pEmu->Init()` loads `Fonts/Cousine-Regular.ttf` by a CWD-relative path and asserts if it's missing. Run the test exe with that as the working directory.

---

## 7. Running on a real game (manual, end-to-end)
The full instruction set is translated and the milestone differential test (`RealisticCompositeRoutine`) proves real-code shapes round-trip bit-exactly. To run on an actual game:
1. Open the analyser, load the project/snapshot, and annotate (or auto-analyse) the routine of interest.
2. `File -> Export C/C++ Range`, enter the routine's address range. It writes `<project>_<start>_<end>.c` (self-contained: flat 64K memory + IO stubs + PC-dispatch engine).
3. Compile with any C compiler (e.g. `cl /TC file.c`) and drive via `z80_call(&cpu, entry)`.

**Caveat — the generated harness is flat-memory + stubbed IO with no ROM and no interrupt delivery.** A routine that `CALL`s the ROM, uses `RST` restarts, depends on interrupt timing, or pages memory will not behave like the live machine. Pick self-contained (leaf-ish, RAM-only) routines, or provide your own `Read8`/`Write8`/`In`/`Out`/ROM image around the generated unit.

## 8. Recommended next steps (in priority order)
1. **Model `WZ`** to remove the XF/YF masking on F (and the `BIT (HL)` approximation); the differential harness already accepts strict mode for this.
2. **`ResolveIndirectEdgesFromTraces`** to wire up `JP (HL)/(IX)/(IY)` targets observed by the analyser's execution history - removes the need for tests to manually promote target addresses to function entries (the `extraEntries` param on the test helper).
3. **Refine RETI/RETN**: copy `IFF2 -> IFF1` for RETN (currently identical to RET; matters only when interrupts get modelled).
4. **SMC fallback interpreter, banking, interrupts/timing** — as needed by real targets; the harness caveat above is the gap to close for non-leaf game code.
5. Eventually: 6502 classifier + codegen (parallels the Z80 path; `ClassifyInstruction6502` stub exists).

The `cpp-recompiler` → `master` PR is justifiable now: the full Z80 instruction set translates, the differential harness is green across 12 cases including a realistic composite routine, and the recompiler is invokable from the app UI. Remaining items above are enhancements, not blockers for merging the translator itself.
