nvc-sv is a fork of [nvc](https://github.com/nickg/nvc).  This file lists the
nvc-sv releases first, newest first, then the nvc-sv changes made before its
first public release, then the history of upstream nvc from which nvc-sv was
forked: the upstream changes after 1.23.0 that are merged into nvc-sv, and the
upstream releases up to 1.23.1.

## Unreleased
- JIT & LLVM codegen:
  - Guard the x86-64 `R_X86_64_PC32` branch-veneer helper call in `code_load_elf` and x86-only SIMD helpers in `jit-intrin.c` so Linux ARM64 builds compile cleanly without warnings.
  - Support `R_AARCH64_JUMP26`, `R_AARCH64_ADR_GOT_PAGE`, `R_AARCH64_LD64_GOT_LO12_NC`, `R_AARCH64_ABS64`, and `R_AARCH64_PREL32` relocations with 8-byte aligned veneers/GOT slots in `code_load_elf` on Linux ARM64.
  - Emit AArch64 (`EM_AARCH64`) in-memory DPI export stub shared libraries in `dpi_stub_load` so DPI-C exported functions and tasks work on Linux ARM64.
  - Preserve native pointer SSA values (`LLVM_PTR`) instead of eagerly inserting `ptrtoint`/`inttoptr` round-trips in `jit-llvm.c`, emit typed static `alloca`s at the entry block for `MACRO_SALLOC`, reuse single-definition entry-block registers directly, and deduplicate multi-edge PHI predecessors — unlocking LLVM SROA and BasicAA on local stack allocations and unconstrained-array descriptors (`jit_sroa1`).
  - Add thresholded hot behavioral `LLVM_O2` tier-up (default threshold 1024 calls via `NVC_JIT_BEHAV_REOPT`, `NVC_JIT_BEHAV_OPT=0|1|2`, eligible non-island behavioral functions with `16..8192` IRs, host CPU/features enabled by default via `NVC_JIT_HOST_CPU`, behavioral `O2` loop unrolling, `--fast-compile` opt-out, and separate `behav:O1`/`behav:O2` JIT cache keys), excluding straight-line SV/VHDL wiring wrappers (`V_PORT_MAP`, `V_ASSIGN`, `V_GATE_INST`, `V_NET_DECL`, `V_TCHECK`, `T_PARAM`, `T_ASSOC`) and `NVC.VERILOG.*` runtime helpers so hot RTL wiring and wire resolution do not waste warm RSS or stall exit (`jitcache_behav1`, `jitcache_behav2`).
  - Widen `mir_vreg_t.first` from 16 to 24 bits (bumping `NVC_MIR_PERSIST_ABI` to 8) with overflow guards in MIR linear-scan register allocation, and cap distant store-to-load forwarding of persistent variables in `MIR_UNIT_INSTANCE` GVN so modules with 65k+ scalar wires no longer wrap virtual register indices or crash in `JIT_EXIT_RESOLVE_SIGNAL` (`vlog_many_wires`).
- SystemVerilog:
  - Fix streaming concatenation bounds, ordering, and targets: clamp dynamic/queue stream slices to the live length, recurse dimension-by-dimension across mixed fixed/unpacked struct array fields, handle fixed arrays of unpacked structures, reals, typedef slices, and parameterized slice types, support continuous assignment streaming targets, and preserve IEEE 1800-2017 right-padding and narrower-fixed-target diagnostics (`compat0321_stream1`, `svstreamw1`).
  - Fix wide and 64-bit `randc` occupancy keys and unsigned `dist` `$` upper bounds so widths below 64 bits sample the full range evenly instead of collapsing to `UINT64_MAX` (`compat0321_crv1`).
  - Propagate carry and unknown bits across words in wide `number_add` and compute the width of `INT64_MIN` without `llabs` overflow (`compat0321_number1`).
  - Include method-call receivers in `always_comb` sensitivity while skipping compiler-generated deferred assertion queues, static class/subroutine receivers, `this` references, and mutating queue/array methods per IEEE 1800-2017 §9.2.2.2.1 (`compat0321_sens1`).
  - Defer class method bodies until the enclosing design unit ends, preserve compilation-unit forward classes across design-unit boundaries while still diagnosing unresolved forward classes, fall back safely on unresolved scoped type placeholders, rebuild only base-chain scopes for late bases (including property initializers), clear parser pending tables on reset, and lower static calls through interface/module instances (`compat0321_class1`).
  - Normalize reversed unpacked array and interface-array port slices to the declared element order without mutating frozen ASTs, including parameterized slices during lowering (`compat0321_iface1`).
  - Reject reversed slices on explicit-range unpacked arrays while keeping C-style `[N]` dimension normalization, reorder wider left-streaming unpack sources before truncating, skip unbound hierarchical method callees in `always_comb` sensitivity, align `vlog_is_up` equal-bound `[N:N]` indexed part-selects with IEEE 1800-2017 §20.7, preserve shift-amount signedness in `svcore`, and free per-thunk `stream_ast` maps during `vlog_lower_cleanup()`.
  - Guard null SystemVerilog `event` handles across trigger, non-blocking trigger, `.triggered`, and event wait paths per IEEE 1800-2017 §15.5.5.2, and emit runtime null-handle checks before dereferencing `semaphore` and `mailbox` method receivers (`r20320_sv_event`, `r20320_sv_ipc_null`).
  - Handle unpacked and packed struct members, associative arrays, and associative array elements cleanly in `std::randomize` constraint lowering (`r20320_sv_stdrand`).
  - Implement runtime `wait_order` tracking so persistently triggered first events and same-delta event triggers preserve ordering per IEEE 1800-2017 §15.5.4, and emit a runtime error on `wait_order` failure when no `else` clause is specified (`r20320_sv_wait_order`, `r20320_sv_ipc_null`).
  - Mark `fork..join`/`join_any` and `wait fork` waits for named-block `disable`, kill `fork..join_none` children spawned inside disabled named blocks or tasks, and detach/free fork groups when their parent task is killed or destroyed (`r20320_sv_fork_disable`).
  - Reference-count `sv_group_t` separately from live child counts, track per-task fork groups in an O(1) intrusive list with O(1) swap-remove indices for `sv_all_groups` and active `sv_named_groups`, and tear down remaining groups after `cleanup_scope()` so pinned forked processes neither trigger quadratic scans nor dereference freed groups (`svblkdisable1`, `svfork_perf_pin`).
  - Fix `fork..join_none` capture of automatic fixed-size unpacked arrays by boxing escaping unpacked arrays on the heap, checking pointer-typed boxed variables accurately, copying multi-element by-value captures, and collecting `fork_escape` variables in functions (`r20320_sv_fork_capture`).
  - Fix SystemVerilog preprocessor and `config` bugs: defer freeing active macros during `` `undefineall `` via `retire_macro` to prevent heap use-after-free, reset comment lexer state and guard EOF in macro definitions to prevent infinite loops on unterminated block comments, guard `current_module == NULL` in `coerce_implicit_net` for top-level `bind` directives, close `` `include `` file descriptors after mapping and reject non-regular/directory includes cleanly while accepting `/dev/null` (`NUL` on Windows) as empty input, and store and evaluate IEEE 1800 `config` `liblist` clauses (default, cell, instance, hierarchical inheritance) and library-qualified `use` targets (`r20320_sv_pp`, `r20320_sv_bind_sep`, `r20320_sv_config_liblist`).
  - Reject unknown or excessive assignment-pattern replication counts (`> 2^24`), check positional item counts against unpacked struct members and outer packed array ranges, and guard `vlog_pattern_items` and unpacked struct field indexing against overflow and out-of-bounds access (`r30320_sv_pat`).
  - Widen unsized decimal literals beyond 32 bits without truncation (shrinking signed/unsigned widths to exact `MAX(32, mag_bits + signed)`), return the base-type default value from enum `next()`/`prev()` on non-members with modulo-`N` constant step wrapping, and reject negative unsized literals on unsigned enum base types and mismatched explicitly sized enum literals (`r30320_sv_lit_enum`).
  - Compute exact constant packed bit widths (and `real`/`realtime`/`shortreal` alias widths) for parse-time `$bits` folding via `type_const_bits`, falling through to semantic/lowerer handling for dynamic, unpacked, parameter-dependent, or oversized types (`r30320_sv_bits`).
  - Guard `specialise_class()` against circular parameter defaults and parameter types before replaying defaults or parameter types (`MAX_SPEC_DEPTH` + overflow unwind), preventing unbounded recursion and heap exhaustion (`svclass_rec_default`).
  - Drain unresolved compilation-unit (`V_NAMESPACE`) forward class declarations and their forward specialisations before freezing the namespace arena, guard forward class/type/lookup resolution against frozen arenas, restrict scoped type resolution on incomplete bare forward typedefs to `typedef` declarations per IEEE 1800-2017 §6.18, and reject packed range bounds outside 32-bit signed integer range (`svclass_fwd_unit`).
- Constrained random:
  - Replace the fixed 16-entry TLS `seed_stack` with dynamically grown storage for deeply nested `randomize()` calls, and fix wide `V_DIST` bounds/dynamic weights/`INT64_MAX` saturation, narrow and wide bit/part-select shifts, `foreach` soft-constraint element slots, wide `randc` rollover and domain-walk fallback, and nested unpacked-struct resizable array sizing (`crv_rt6_fixes`).
- Mixed-language elaboration:
  - Allow zero-width open VHDL ports to be left unconnected from Verilog instances (`compat0321_m2`).
  - Support scalar `std_logic` generics across Verilog/VHDL boundaries (using a 1-bit unsigned value from VHDL to Verilog), reject metavalues and non-binary string literals cleanly without falling through in `elab_vlog_number`, and allow underscore separators in binary-string vector generics (`compat0321_m5b`, `compat0321_mvec`).
  - Add an echo-guarded reverse `WATCH_EVENT` proxy for mixed external names (plus a 2-slot mixed-bridge echo buffer and force checks across all nexus), set `m->quiet.next_is_delta` on blocking zero-delay packed deposits, and reject non-zero `sv_off` external-name offsets with a clean diagnostic (`redteam_misc1`).
- Formal, SDF, coverage, CLI, and VHPI:
  - Reject SVA repetition bounds above 63 before casting to `int` and fail cleanly past `MAX_TGBA_DEG` in Buchi conversion (`compat0321_formal1`).
  - Consume SDF braced condition closing braces once, check `consume(tSTRING)` in `p_qstring()`, handle ternary conditions and dynamic token arrays beyond 128 tokens in SDF condition normalization, and reject non-finite or out-of-range delay values before `llround` (`compat0321_sdf1`, `redteam_misc1`).
  - Remove duplicate `strtok` advance, stop line processing after invalid commands, strip CR/split on tabs, and abort report/export on errors in coverage exclude files (`compat0321_cover1`, `redteam_misc1`).
  - Preserve explicit `--2state=off` overrides at run time, fix `ident_glob()` zero-character `*` matching, reject empty strings in `parse_int()`, and align persisted environment flags (`redteam_misc1`).
  - Validate UTF-8 sequences per RFC 3629 in `--messages=json`, `--scan`, `--scan --symbols`, and `--fsm` JSON writers (escaping `0x7f`, encoding ISO-8859-1 and invalid bytes as UTF-8, and preserving valid UTF-8 paths without double-encoding), check `-H`/`-M` size parsing for `ERANGE` and multiplication overflow, and support SystemVerilog and mixed-language work libraries in `--print-deps` / `--make` (`r30320_scan_json`, `r30320_cli_deps`).
  - Validate `value_p` before dereferencing `format`, bound `vhpi_from_string` copies with `strnlen`, guard against NUL bytes in logic-vector mapping, and NUL-terminate integer strings before parsing (`compat0321_vhpi`).
  - Disambiguate colliding `--netlist` port and pin names deterministically with `#2`, `#3`, ... (fixing OOB reads, duplicate JSON port keys, and merged process pins) and preserve/decode SystemVerilog string parameter escapes and control bytes (`r30320_netlist`).
  - Enforce IEEE 1735 protection rights on SystemVerilog hierarchical references, VHDL external names, `--netlist` export (blackboxing protected sub-blocks in wrapper netlists), `--emit-formal-rtlil`/SV formal monitors, VPI debugger helpers (`vpi_nvc_get_frames`, `vpi_nvc_frame_variables`, `x_stmt_probe`, `vpi_nvc_connections`, `vpi_nvc_process_signals`), and VHPI `vhpi_handle_by_name` indexed-name and child-region lookups (`r30320_protect_hier`, `r30320_protect_dbg`, `r30320_protect_vhpi`).
  - Bound recursion depth (`256`) and reject trailing tokens in the IEEE 1735 rights expression parser, failing closed with `PROTECT_ERR_SYNTAX` on malformed control expressions (`r30320_protect_rights`).
  - Validate `.elab.mir` persisted leaf-table `hops`, `port_idx`, `kind`, and `LEAF_MAX_ARGS` bounds and replace release-disabled `assert` checks in `resolve_ancestor_signal` and `rt_init_leaf_scope` with release-active `fatal_trace` guards so corrupt `.elab.mir` files fall back safely instead of segfaulting.
  - Gate `jit_lvn_mul` constant/identity folding on `ir->cc == JIT_CC_NONE` so trapping multiplies retain overflow flags, preserve `ir->arg1` value kind in identity rewrites across `jit_lvn_mul`/`div`/`add`/`sub`, and replace `ir->arg1.int64 = 1` with `LVN_CONST(1)` in `jit_lvn_exp` (`test_lvn15`, `r30320_jit_mul_ovf`).
  - Wire `iff` clock enables into immediate and deferred SVA assertion lowering, accept `@*`/`@(*)` as combinational, reject multi-event, level-sensitive, delayed, and nested assertion timing controls cleanly without affecting assertion-free RTL, preserve escaped SystemVerilog identifiers and full hierarchical/interface member bind paths (disambiguating `formal_*` / `lv_pool_overflow_*` collisions), and inline pure-SVA module-wide `bind` checkers while reporting `sorry` on unsupported `bind`-attached SVA (`r30320_formal_sva`).
  - Reject VHDL `real`, physical/time, and array-of-non-synthesizable types and literals as well as unconstrained or zero-width ports cleanly during formal RTLIL/SV emission instead of lowering them as 1-bit or zero-width wires (`r30320_formal_vhdl`).
  - Fix DPI-C exported packed-vector return ABI to return a pointer to a persistent vector buffer instead of overflowing the 8-byte return slot, defer freeing owned input buffers in `dpi_call_finish` until all output arguments and the return value are copied out, enforce `DPI_MAX_ARGS` and full prototype matching for duplicate exported DPI C names, and free heap strings and partial export state explicitly before fatal diagnostics in `dpi_export` (`r20320_dpi`, `r20320_dpi_dup`, `r20320_dpi_null`).
  - Fix VHPI `vhpiIntVecVal` allocation size for 64-bit integer arrays (`td->elem_bytes`), support `vhpiLongIntVal`/`vhpiLongIntVecVal` reads and writes without 32-bit truncation (mapping 64-bit integer scalars to `vhpiLongIntVal` for `vhpiObjTypeVal`), copy parsed scalar values from string/vector formats when writing foreign subprogram results and variable parameters, and reject NULL/empty/separator-only names in `vhpi_handle_by_name` and `vpi_handle_by_name` (`r20320_vhpi`, `r20320_vpi`).
  - Fix VPI `vpiStringVal` formatting to include and mask the partial most-significant byte for bit widths not 0 or 7 mod 8 (`r20320_vpi`).
- Tcl shell:
  - Validate that `find` receives exactly one trailing pattern argument after option parsing instead of reading at `objv[objc]` or silently ignoring extra arguments (`r20320_tcl`).
  - Check `Tcl_GetStdChannel(TCL_STDOUT)` for `NULL` in `echo` and `copyright`, returning `can not find channel named "stdout"` instead of crashing after `close stdout` (`r20320_tcl`).
- VHDL / stdlib / front-end:
  - Validate `digits` bounds and `snprintf` error returns in `_std_to_string_real_digits` and `to_string_real_format` to prevent truncation, uninitialized reads, and constant-folding crashes on huge precision (`r20320_vhdl_neg`).
  - Fix VHDL-2019 composite `'value`, `'image`, and `to_string`: use `lower_func_result_type` for `ATTR_VALUE`, store unconstrained array fields directly in `lower_record_value_helper`, guard empty/whitespace bounds in `trim_ws` and `lower_array_value_helper`, enforce scalar subtype bounds in record sub-aggregates, format empty records/arrays as `"()"`, and format multi-dimensional arrays recursively (`r20320_vhdl_pos`, `r20320_vhdl_neg2`).
  - Clamp `IEEE.MATH_REAL` JIT intrinsics (`exp`, `sinh`, `pow`) to `±DBL_MAX` instead of returning non-finite `inf` (`r20320_vhdl_pos`).
  - Add bounds, overflow, `integer'low`, and non-positive/invalid unit guards to `NVC.TEXT_UTIL` (`string_to_int`, `string_to_real`, `trim_ws`), `STD.TEXTIO` (`read` based literals, `write(time)` / `unit_string`), and `STD.REFLECTION` (`integer`/`physical` subtype `length`) (`r20320_vhdl_pos`, `r20320_vhdl_neg`, `r20320_vhdl_neg2`).
  - Guard parser/semantic/type error-recovery paths against NULL types in mode view indications, cyclic `T_SUBTYPE` chains in `_type_eq` and `type_base_recur`, NULL/non-view trees in `find_element_mode_indication`, and missing primary units in `primary_unit_of` / `sem_check_instance` (`r20320_vhdl_neg2`).
- `svcore` loader & compiler hardening:
  - Add standalone `LLVMOrcLLJIT` (`JITLink`) object loader (`src/svcore/core-loader.{h,c}`) with once-init symbol resolution, removing `svcore`'s dependency on `src/jit/jit-code.c`, `jit_llvm_native_setup()`, and duplicate global `LLVMParseCommandLineOptions()` calls while keeping Windows COFF `LLVMCodeModelLarge` compatibility and the on-disk cache format unchanged.
  - Define `WIN32_LEAN_AND_MEAN` before `<windows.h>` and use `LLVMOrcCreateObjectLinkingLayerWithInProcessMemoryManager` (with `RTDyld` `ReserveAlloc` fallback) in `src/svcore/core-loader.c` so Windows MSYS2 CLANG64 builds compile cleanly and relocate COFF `svcore` objects via JITLink.
  - Hash deterministic `loc_t`, kind, and tag fields for `MIR_OP_DEBUG_LOCUS` in `gvn_hash_node()` to eliminate ASLR-driven JIT cache misses, and share one deopt restore block per combinational VHDL island process to avoid code/stack bloat.
- VHDL / mixed-language `svcore` (Drop 1):
  - Add VHDL `core-ir` operations (`ABS`, `ROL`, `ROR`, `VMOD`) and transactional `CORE_OP_GUARD` / `CBC_BAIL_IF`, and bump `SVCORE_DIRECT_ABI_VERSION` to `7` with aligned `core_bc_interp()` and LLVM `is_vhdl` gating (`vhdl_svcore_ops1`).
  - Expand VHDL `svcore` AST and memory coverage: initialized, scalar, wide, record, and multi-dimensional memories, wait-on-clock processes, composite functions, procedure calls, loops, assert guards, IEEE packages, and dynamic enum `'val`/`'pos`.
  - Enable bidirectional mixed-language cutouts and fuse eligible mixed VHDL↔SV hierarchies into a single `svcore` region for zero-copy cross-language evaluation (`4.2×–8.2×` speedups; `vhdl_svcore_mixed_fuse1`).
  - Add per-region `has_9s[]` UX01 `_4s` routing with lazy Tier-B `held` 9-state promotion and a `--2state` `t=0` fast path (`vhdl_svcore_has9s1`).
  - Enable VHDL `--wave` and external-name observer parity, fix remote gate clusters, `W_TRIGGER` stranding, pure-VHDL delta commits, closure stores, and unmute queues, and eliminate pure-VHDL `auto` elaboration probe overhead and double prepare while keeping pure-SV/netlist performance regression-free.
- VHDL / mixed-language `svcore` (Drop 2):
  - Add bounded surgical port and single-process cutouts, constant-branch/reset/dynamic-slice lowering, pure-package call lowering, initialized-memory `core-ir` lowering, sparse signal undo-logs with sentinel bloom filters, cached `--vhdl-engine=auto` elaboration probes, and restrict `--vhdl-engine=auto` per candidate block to mixed-fused VHDL↔SV subtrees (`CORE_REG_MIXED_FUSED`) so pure-VHDL SoCs stay on `vhdl-island` even alongside sibling behavioral Verilog modules while mixed hierarchies keep auto-fusing (`vhdl_svcore_drop2a1`, `vhdl_svcore_auto_mixed1`).
  - Enable direct 64-bit VHDL inter-region arena bridges (`SIG_F_CORE_BRIDGE`) with dynamic Mode-B ↔ Core handoff and `t+1δ` delivery, split pure-VHDL and `CORE_REG_MIXED_FUSED` clocked commits into two IEEE 1076 delta phases with hold-time-safe clocked demotion and exact per-signal wakeup/driver sync, isolate per-input VHDL `x_bit` slots with dynamic `in_x_bucket_cnt`, and enable per-superblock `9s_ext` Tier-2 dispatch (keeping the 64-step Tier-2 cap for non-VHDL regions and 256 for VHDL) (`vhdl_svcore_lrm_delta1`).
  - Improve IEEE 1076 / `NUMERIC_STD` metavalue warning fidelity: path-conditioned `CORE_GUARD_IEEE_WARN`, `TO_01`/`TO_X01` 4-state handling, narrowing truncation warnings, `CBC_F_IEEE_WARN` on `CBC_NEG`/`CBC_ABS` (`SVCORE_DIRECT_ABI_VERSION` bumped to `8`), metavalue propagation in `MINIMUM`/`MAXIMUM`, and `TO_INTEGER` overflow traps.
  - Keep `__svcore_register`, `__svcore_register_shell`, and VHDL `$core_reg` helper calls live through both `vcode_opt()` and MIR dead-code elimination when a mixed-fused or VHDL region root has no local bindings (`vhdl_svcore_mixed_regdce`).
  - Skip VHDL-owned materialised nets (`cm->decl == NULL`) in `vlog_lower_core_region_root_ex` and `split_writable_nets`, and keep Mode-B lowering active for `CORE_REG_MIXED_FUSED` cutout shells and parallel Verilog lowering (`vhdl_svcore_mixed_mat`).
  - Fix VHDL island and `svcore` runtime traps: Mode-B div-by-zero checks (preventing `SIGFPE`), negative-exponent and out-of-bounds element-index traps, and widened 64-bit signed integer arithmetic/subtype bounds checks (`vhdl_rt4_traps`).
- Build & Windows:
  - Set an 8 MiB stack size (`-Wl,--stack,8388608`) on MinGW/Windows builds in `configure.ac` to match Linux's default stack size and prevent stack overflows on deeply nested SystemVerilog/VHDL expressions (`test_crash22`).

## nvc-sv 0.32.0 - 2026-12-28
- JIT cache:
  - Include fused direct-ABI intrinsic classification (`jit_classify_direct_intrinsic()`) and `__svsim_mark` identity in `jit_cache_prepare_slots_sym()` cache keys and bump `NVC_JIT_CACHE_ABI` to `7`. Previously, non-MIR functions with identical IR shape differing only in a fused callee (such as `cl_fix_add` vs `cl_fix_sub` calling `numeric_std."+"` vs `"-"`) could share a cached object file and execute the wrong operation (`jitcache_direct1`).
- SystemVerilog / VHDL `svcore` direct LLVM backend:
  - Add compact, MIR-free `core_bc` bytecode (`src/svcore/core-bc.{h,c}`) embedded inside `core_desc` (v28) with canonical SHA-256 deduplicated shapes shared between `_2s` and `_4s`, a lock-free thread-safe interpreter (`core_bc_interp()`) for cold calls and fallbacks, and standalone `-e` deferred precompilation that no longer reopens `.elab.mir`.
  - Add a direct `core_bc` → LLVM C API backend (`src/svcore/core-emit-llvm.c`, enabled with `ENABLE_LLVM`) emitting raw C-ABI leaf functions (`comb`, `latch`, `ff`, `mw`, `arst`, including `vhdl_core`) directly into `code_cache` with zero `$svsim_core_*` leaf MIR units, host CPU/features, `LLVMCodeModelSmall` + `LLVMRelocPIC`, `invariant.load` metadata, `MD_prof` cold-splitting, shift/div UB guards (with restoring binary long division for wide vectors), pure SSA with no per-vertex `alloca`s, `NVC_SVCORE_LLVM_OPT` opt-level selection, and `NVC_SVCORE_VERIFY_LLVM=1` differential parity checking against `core_bc_interp()`.
  - Bake in sink-only store elision, aliased 2-state output coercion, SCC inner fixpoint snapshots in SSA registers, power-of-2 static memory in-bounds proofs, and unsigned non-negative dynamic slice peeling inside `core-bc.c`.
  - Switch `core-rt.c` to atomic raw C-ABI dispatch across single- and multi-threaded paths, update `jit-code.{h,c}` with `code_blob_finalise_raw()` and PE/Mach-O REL32/SIGNED relocations, and add `jit_cache_was_hot_hash()`/`jit_cache_mark_hot_hash()`.
- SystemVerilog / `svcore` runtime & JIT layout:
  - Precompute direct `(in_idx, bit)` mappings and per-input dirty-domain lists for primary clock and async-reset domains in `core-rt.c`, eliminating the per-edge `O(n_inputs)` `find_input_for_slot()` scan in `check_clk_domains()`/`check_arst_domains()`, and remove backwards `unlikely(reg->two_state_mode)` hints on hot paths (`svcore_clkdom_2s1`).
  - Resolve and precompile `_2s` units contiguously in topological order ahead of `_4s` units, defer `comb`/`latch`/`ff`/`mw` `_4s` handle resolution lazily in both `--2state=all` and 4-state mode (mutex-protected for thread-safe `SVCORE-MT` fallback; `arst_4s` and async-reset `mw_4s` remain eager, `NVC_SV_CORE_4S=1` restores eager `_4s`), and bypass `jit_run_guarded` (`_setjmp` + `jit_batch_begin/end`) in `rt_svcore_eval`/`rt_svcore_commit` via `core_run_fast()` (guarding cold non-native fallback calls individually).
  - Cap `tier2_try_build()` eligibility at `h->n_steps <= 64` (down from 256) to avoid oversized mid-run megakernel compilation, cutting peak RSS by 337 MB (`-45%`) and instructions by 13.5–15.6% on `c910h` and reducing peak RSS on `c906cm`.
  - Lazily `zstd`-compress the `core_bc` payload (`ins`/`u32_pool`/`u64_pool`/`scc_outs`) inside `desc_blob` (CORE_DESC_VERSION 29) while keeping `shapes[]` metadata uncompressed, decompressing on demand behind a `load_acquire`/mutex guard only on cache misses, interpreter calls, or LLVM codegen/verification — cutting warm `c910h` RSS by 43 MB in 2-state and 26 MB in 4-state and shrinking `.elab.mir` across all designs with zero decompressions on warm cache-hit runs.
  - Coalesce adjacent `ff_sub` entries with contiguous slot offsets and identical effective wake masks into runtime multi-word `ff_run` entries (`src/svcore/core-rt.c`), using branchless XOR `diff_a`/`diff_b` accumulators in both single-threaded (`commit_pending_ff_banks_ex`) and multi-threaded (`svcore_rt_mt_commit_ff_bank`) FF commits.
  - Add `SIG_F_CORE_BRIDGE` direct 64-bit arena bridges (`svcore<->svcore` and `svcore<->svsim`) for sole-driver, full-width, offset-0, non-VHDL signals with only inline `svcore`/`svsim` watchers, shadow-syncing `sig->shared.data` for unwatched reads, disabling under `--wave`, and permanently tearing down (syncing `last_value`) on `force`/`release`/deposit/external watch attachment (`svcore_bridge_coalesce1`).
- SystemVerilog:
  - Support macro-stringified `` `include `"..."`" `` paths in the preprocessor per IEEE 1800-2017 §22.4 / §22.5.1 (`vlog_pp_inc_quote1`).
  - Allow clocking-block drives (`cb.sig <= expr` and `vif.cb.sig <= expr`) inside functions per IEEE 1800-2017 §13.4 / §14.16 (`vlog_clocking_func_drive1`).
  - Downgrade multiple continuous assignments to a variable from an error to a warning under `--relaxed` while keeping strict IEEE 1800-2017 §6.5 / §10.3.2 enforcement by default (`vlog_relaxed_multi_assign1`).
  - Scan module-level `task` and `function` declarations during RTL-island external-signal prescanning (`vlog-island.c`) so island-updated variables read or written by tasks/functions (including hierarchical testbench calls) are properly published (`vlog_island_task_read1`).
  - Flush deferred class specialization scopes at the end of `program` blocks (`p_program_declaration`) and guard NULL names in `mir_persist_write_file` sorting (`vlog_program_spec1`).
  - Evaluate unfolded constant range expressions in `vlog_same_result()` and `vlog_equivalent_elements()` so virtual method overrides and unpacked array assignments with expressions like `[W-1:0]` match already-folded base types, and downgrade virtual method visibility mismatches to a warning under `--relaxed` (`vlog_virt_override_const1`).
- Mixed-language simulation:
  - Support connecting VHDL `BIT`, `BIT_VECTOR`, `BOOLEAN`, `INTEGER`, and `REAL` signals to Verilog/SV `wire`/`reg`/`logic`/`integer`/`real` component ports (adding `t_logic`/`t_logic_array` overloads in `NVC.VERILOG`, lowering scalar/integer boundary converters, and propagating multi-hop `SOURCE_PORT` updates during `model_reset`) (`mixed_port_types1`).
  - Match VHDL extended/keyword port identifiers (`\next\`, `\In\`, `\in_\`, `\out\`) against Verilog port names in `elab_mixed_binding()` (`mixed_kwports1`).
  - Support direct VHDL `entity work.<mod>` instantiation of Verilog modules with parameter-dependent port widths (`[W-1:0]`), string/real parameter defaults (`parameter MODE = "MINI"`), and non-constant dependent parameter defaults (`parameter DW = W * 2`) (`mixed_direct_param1`).
  - Allow Verilog-2005 output port connections to drive `reg` variables under `--relaxed` (`p_port_conn_flags`) for mixed-language pass-through wrappers while preserving strict IEEE 1364-2005 checking by default (`mixed_passthrough_reg1`).
  - Preserve case sensitivity of VHDL extended identifiers (`\In\` vs `\in\`) and Verilog wrapper ports during component/entity binding and port-map matching (`ident_vhdl_eq` in `sem.c` and `elab.c`), preventing port-aliasing crashes and length mismatches (`mixed_extcase1`).
  - Propagate `deposit_signal()` updates across `SOURCE_PORT` outputs even when `SIG_F_ISLAND` is not set (`rt/model.c`), fixing SystemVerilog `always_comb` blocking assignments to `output real` ports connected to VHDL signals (`mixed_real_comb1`).
- VHDL `svcore` 9-state fallback: `CORE_REG_VHDL` regions now keep their dual Mode-B VHDL islands/processes and start in exact IEEE-1164 Mode B, promote to 2-state `svcore` with bounded reset-warmup backoff once all inputs, bound FFs, and memories are strictly `'0'`/`'1'` and unforced (`vhdl_core_can_promote`/`vhdl_core_promote`), and demote back to Mode B on any non-`'0'`/`'1'` input, X/Z/W taint, pure-clock non-2-state transition, interior `force`/`release`, VPI/VHPI write, or external-name attachment (`vhdl_core_demote`), preserving `'U' xor 'U' = 'U'` and `NUMERIC_STD` metavalue warnings (`V1-s81`, `vhdl_svcore_u_prop1`, `vhdl_svcore_promote_demote1`, `vhdl_svcore_matrix1`, `vhdl_svcore_mt_promote1`, `fastpath_9state_boundary1`, `fastpath_vhdl_ext_wave1`). Fixes slice-FF `bit_off` binding, `CORE_VS_SCALAR_INT` element-stride sizing, same-delta clock-edge + `'X'` re-sampling, `rt_super_domain_t` muting/commit guards, NBA-phase wake scheduling, `--threads > 1` (`SVCORE-MT`) & output-shadow reset across mode transitions, and `RANGE_EXPR` prescan safety (`vhdl_gc_tlab_stress1`).
- VHDL `svcore` full-SoC lowering (`W2C.1`): assemble disjoint slice drivers into a single flat MSB-first `CORE_OP_CONCAT`, push `CORE_OP_EXTRACT` through uniform common-base `MUX_IF`/`PART_INSERT` trees, raise `bypass_slice_extracts` depth to 256, scalarize record/small-array local variables in processes and pure functions, evaluate pure-integer constant helper functions for vector width expressions (plus context-aware `'left`/`'right`/`'length` and `T_OPEN` default conversion arguments), allow child-block read-only observers and general `PORT_OUT` child cutouts (`lower_emit_svcore_vhdl_binds` `any_child` check for `vhdl_in_binds`/`vhdl_out_binds`), and skip `std_match` constant wildcard pattern strings during prescan (`vhdl_svcore_rec_var1`).
- VHDL `svcore` Option A+C hooks & dirty-state cutouts:
  - Gate `rt_svcore_vhdl_on_sig_write`/`on_sig_force`/`on_observer_attached` on a per-signal `SIG_F_VHDL_CORE` flag, cache `isl->vhdl_muted` directly on `rt_island_t`, skip `rt_svcore_vhdl_pre_island`/`rt_svcore_vhdl_tick` when inactive, cap demotion flap loops (`vhdl_demotions >= 4`), and stop interior Mode-B processes/watches/port mirrors from setting `vhdl_ext_observed`.
  - Persist `vhdl_cutouts` in `core_desc` (v27) so separate `-e`/`-r` invocations preserve `PORT_OUT` Mode-B cutouts, apply child `PORT_IN` default initializers for open ports, and carve out unreset `std_logic` memory/FF child blocks as Mode-B cutouts under `--vhdl-engine=core` (`vhdl_svcore_dirty_cutout1`, `NVC_VHDL_NO_DIRTY_CUTOUT=1` fallback).
  - Fix two `--vhdl-engine=core` X-taint demotion mismatches (`CPU_FRONTEND_INST` and `CPU_TRACE_INST` on `neorv32`) plus cutout-shell `-e`/`-r` island topology parity: exclude `PORT_OUT` cutout-driven parent signals from `mat_nets`, drop aliased cutout `PORT_IN` outputs, skip unpacking combinational outputs/mats while `dirty_ins` are pending (`vhdl_svcore_cutout_demote1`), validate all `dirty_ins` before ingesting in `ingest_dirty_inputs()`, pass pre-edge inputs into `rt_island_vhdl_mute()` to refresh combinational outputs without post-edge overwrites on rising-edge demotion (`vhdl_svcore_edge_demote1`), and track reheated VHDL cutout shells in `svcore_note_cutout_shell()` / `reheat_block()` so `-r` keeps the exact same child-inline island layout persisted by `-e`.
  - Tighten `--vhdl-engine=auto` eligibility (skip unreset `std_logic` state, unpromotable, or `< 256`-FF subtrees and probe before setting `want_vhdl_core` in `elab.c`) to avoid wasted dual-lowering elaboration on unreset-heavy SoCs.
- Multi-core simulation (`--threads=N`):
  - Implement Phase 2 of `SVCORE-MT` (`perf-svcore-mt2`): lazily defer `svcore_mt_reg_build()` and worker-pool creation until a region clears a 64-epoch single-thread warmup and exceeds the median per-epoch threshold (bypassing short/tiny runs with zero extra RSS or startup cost; `NVC_SV_CORE_MT_FORCE=1` still activates immediately), upgrade inter-epoch worker wakeups to a portable timed busy-spin (~100 µs via `pause`/`yield` before parking in `futex`/`pthread_cond_wait` at 0% idle CPU) with longer intra-epoch barrier spins, pack active thread counts into `epoch_seq` for tear-free atomic dispatch, coarsen DAG scheduling into `T..2T` static-pinned macro-tasks with an owner-tile affinity grace window before stealing, use median-based ST-vs-MT probing (10% win margin below 100 µs, 5% at or above 100 µs), adapt `mt_min_bks` for regions with `< 16` FF banks, and defer presample disable checks past early cold/reset epochs (`svcore_mt_lazy1`).
  - Implement Phase 1 of `SVCORE-MT` (`--threads=N`) and remove `--threads > 1` fallback regressions in `svcore`, `svsim`, and `rt/island.c` — keeping `.elab.mir` reusable across thread counts, preserving Mode A / `direct_pub` / `island_pack` / `dirty_bits` fast paths in `island.c`, aligning `svcore` unit slots to 64-byte cache lines (`core-sched.c`), and adding a 2-level registered-boundary affinity tiler + guaranteed-acyclic macro-task DAG coarsener ($M \le 64$) + adaptive spin-futex worker pool with Chase-Lev stealing, lock-free `ready_mask`, bounded spin-backoff, useful-tile worker cap, lock-free per-worker dirty accumulators, adaptive root-clock FF pre-sampling, and `--wave` support while leaving `--threads=1` on the untouched single-thread fast path (`svcore_mt1`).
  - Keep `svsim` active under `--threads > 1` and add a YAWNS conservative positive-delay multi-core windowing engine (`SVSIM-MT`) for post-route SDF netlists, partitioning the netlist into balanced tiles across positive-delay `INTERCONNECT`/`IOPATH` stages (`Delta_cut > 0`) with lock-free per-tile delay queues, SPSC cross-tile outboxes, portable spin-futex worker barriers, adaptive demotion, bounded spin-backoff guardrails, and deterministic post-epoch inbox draining and timing-check reporting (`svsim_mt_yawns1`, `NVC_NO_SVSIM_MT=1` fallback).
  - Add `SVSIM-MT` Phase 2 optimizations: exact reverse-Dijkstra per-event `safe_dist` dynamic lookahead with lazy per-tile `safe_heap` (eliminating non-boundary `bdy_nets` inflation from `< delta_cut` closure), dual-initializer (farthest-seed BFS region growing + balanced LPT) 8-pass FM min-cut partitioning (keeping the lower-cut partition), balance slack widened to `1.25x` for `tau`, zero-message Phase 2 drain skipping encoded in the Phase 1 barrier word, inline portable pause/yield spin barriers before futex sleep, fast `t_bdy0 <= t_min0` check before `model_next_non_svsim_time`, and a longer `16384`/`65536` adaptive warmup/window to avoid false demotion during reset (`svsim_mt_lookahead1`).
  - Implement Phase 3 pure-VHDL and mixed-language lowering into `svcore` + `SVCORE-MT` (`--vhdl-engine=auto|core|islands|off`, `NVC_VHDL_ENGINE`, default `auto` at `>= 64` RTL processes) via `src/vhdl/vhdl-core-lower.{h,c}` — adding `CORE_REG_VHDL` runtime semantics (skipping pre-`procq` `SVCORE_SLOT_UPDATE`, publishing external VHDL outputs via next-delta `sched_island_publish`, exact IEEE 1164 `rising_edge` vs `clk'event and clk='1'` edge semantics, `CORE_INIT_STD_U` `'U'` initialization, 9-state `'Z'/'W'/'L'/'H'/'-'` cutouts, and `.elab.mir` persistence via `<root>$core_reg`/`<root>$core_find` helpers), hierarchical block flattening with record/array leaf scalarization, inferred 1D RAMs, constant 1D ROM lookups, `ROTATE_LEFT`/`ROTATE_RIGHT` intrinsics, disjoint slice drivers, pure function inlining, and coexisting read-only observer processes and child cutouts (`vhdl_svcore1`).
- SystemVerilog / SDF performance & memory:
  - Host `ICESTORM_RAM` and `SB_RAM40_4K` inside `svsim` by pruning constant-false `V_IF` branches during side-effect scanning (avoiding spurious `OBS_DEPOSIT` from dead `$readmemh` calls), extending flat init-block analysis and lowering to constant `V_IF`, bounded constant `V_FOR_LOOP`s, and unpacked memory element writes, lowering pure 1-bit pull-down/pull-up and xor-constant port-map wrappers as transformed `svsim` input port links (`x_svsim_link_xform`), and skipping `V_PORT_INPUT` net default values in driver scanning (`svsim_icestorm_ram1`).
  - Host read-only and verified single-driver `inout` module ports (such as unidirectional `SB_IO` pads) inside `svsim` using a per-`(body, port_decl)` whole-hierarchy driver analysis (`svsim-plan.c`), while keeping genuinely bidirectional or contended `inout` nets in the kernel with full 4-state resolution (`svsim_sb_io1`).
  - Prune spurious `svsim` kernel publication of `V_SPECIFY`/hosted `V_TCHECK` internal references (fixing `ice40-pico-full` `pub` from 66,640 to 1,234), skip dormant `$dumpvars` pins unless waveform dumping is active, count multi-driver bodies per cloned body to avoid false `OBS_MULTI_DRIVER` errors, and eagerly probe 4-state LUT support masks before dead-code pruning so constant-muxed parameter-shared FF outputs and unreachable cones are eliminated (`svsim_param_ff_dce1`, `NVC_SVSIM_NO_LUT_DCE=1` fallback).
  - Add inline 1-bit 2-state stage delay caches, a 4096-slot hierarchical bitmap timing wheel with overflow min-heap and exact timestamp buckets (single-thread and per-tile `SVSIM-MT`), an inner `rt_svsim_run_until` fast-forward loop, and tile-local fast NET-stage flush/LUT dispatch in `svsim` (`svsim_wheel_pulse1`, `NVC_SVSIM_NO_WHEEL=1` and `NVC_SVSIM_NO_FAST=1` fallbacks).
  - Host eligible SDF timing checks (`rt_tcheck_stage_t`) natively inside `svsim` with deferred kernel attachment, avoiding spurious `SVSIM_NET_PUB` publishing and kernel `WATCH_POSTPONED` watch wakeups on gate-level SDF netlists (`NVC_SVSIM_NO_TCHECK_ADOPT=1` fallback).
  - Allocate virtual `svsim` link nets for single-driver `IOPATH` (`RT_PD_KIND_PORT`) outputs feeding `INTERCONNECT` (`RT_PD_KIND_NET`) stages, keeping routed netlist delay chains inside `svsim` without bouncing through kernel drivers (`NVC_SVSIM_NO_VLINK=1` fallback).
  - Fix JIT `hints.bin` poisoning and cross-design collisions by marking units hot only after compile completion, keying hints on the persisted MIR digest, skipping already-cached `.o` files via `faccessat` during `jit_precompile`, and deferring `svcore` precompilation past `lib_save`, `mir_persist_write`, and elaboration teardown.
  - Lower the default `OPT_SPARSE_THRESHOLD` to `16 Mbit` and weight sparse-array promotion by module instance count (with a `512 Kbit` per-array floor so small register files stay dense; `vlog_sparse_banked1`), cutting simulation peak RSS on banked SoC SRAMs.
  - Fix `svcore` writable-net cut-point splitting (`split_writable_nets`) to redirect non-writable materialised alias nets (such as `bind` monitor input ports connected to a forced register) to the cut-point input net rather than inheriting `CORE_MAT_WRITABLE` and skipping publication (`fastpath_vis_force1`).
  - Add 4-state-sound `svcore` fast paths and lazy Tier-2 `_2s` superblock execution: enable-guarded `MEM_RD` with per-64-word clean-block bitmaps (`svcore_guarded_mem_x1`), branch-guarded mux/and/or input X-bails with 64-bit `b_epoch` dependency bloom filters (`svcore_guarded_mux_x1`), pass-through/ICG gated-clock folding with single-thread FF bank packing and in-JIT quiet-FF commit skipping (`svcore_icg_fold1`), and lazy runtime Tier-2 `_2s` superblock megakernels with LLVM SLP vectorization and loop unrolling triggered after 2,000 active clock edges (`svcore_tier2_mega1`, `--jit-tier2={auto,on,off}` / `NVC_JIT_TIER2`).
  - Add `--fast-compile` (`NVC_FAST_COMPILE=1`) global/elaboration/run CLI option for short-test regression farms to minimise cold compile latency (LLVM `-O0` JIT, disables Tier-2 superblocks and elaboration precompilation; `cli_fast_compile1`).
- SystemVerilog / `svcore` & elaboration: reclaim elaboration temporaries before `svcore` lowering, skip eager `elab_lower` on pure RTL leaf instances, cache instance port lookups and skip redundant hierarchical-reference watcher scans, parallelise `svcore` unit RA/hashing across worker threads with bounded in-order shape dedup, use compact/mmap-backed MIR node arrays, stream compressed `.elab.mir` payloads and release MIR nodes after persistence for standalone `-e`, and extend the fast linear-scan RA to 1–3 block acyclic units (`svcore_par1`, `vlog_skip_lower1`); eliminate dead internal flip-flops and latches via reachability-driven DCE, group derived async-reset domains by state word in `check_arst_domains`, compact `core-opt` vertex arrays in-place, run `svcore` shape deduplication before `mir_optimise(O0)`, buffer SHA-256 writes in `mir_unit_cache_hash_loci`, add a single-block acyclic fast path in `mir_optimise(O0)`, cap repeated missing port connection warnings at 16 unless `--verbose`, bump `b_epoch` only on `0 -> 1` X-taint transitions, and inline the 2-state combinational step fast path.
- VHDL runtime & RTL islands: reclaim private process TLAB watermarks across completed and resumed suspended procedures and at safe loop headers inside long-running processes/procedures to prevent 64 KB TLAB overflow into `mspace_alloc` (`vhdl_tlab_loop_wait1`), retry `sem_timedwait` on `EINTR` during `stop_world`/`start_world` so `--profile` (`SIGPROF`) does not fail GC thread suspension, hoist `jit_run_guarded` (`setjmp`) out of the per-delta process dispatch loop, add a fast single-process delta shortcut and inline empty-queue/dirty checks in `model_cycle_body`, evaluate `IEEE.STD_LOGIC_1164.RISING_EDGE`/`FALLING_EDGE` triggers and associative memoised resolution functions (including `STD_LOGIC_1164.RESOLVED`) natively in C (`vhdl_trig_res_fast1`), fuse direct-ABI calls for hot `std_logic_1164`/`numeric_std` intrinsics (`to_x01`, vector `=`/`/=`, `to_integer`, comparisons, `+`/`-`, `to_signed`/`to_unsigned`, `resize`) with exact metavalue warning fallback (`ieee_inline_warn_exact1`), filter VHDL island Mode-A FF dirty-mask bits on actual value change, add a fast `!always` path to `island_flush_ext_outs_act`, guard empty phase-callback dispatches inline in `model_cycle_body`, and add single-element fast paths to `heap_insert` / `heap_extract_min`.
- SystemVerilog / VHDL quick performance wins:
  - Make `vlog-lower.c` lowering deterministic across runs by sorting `sv_classes` (`sv_class_subclasses`, `vlog_class_by_id`, `vlog_class_any`) and `sv_spec_scopes`, and iterating insertion-order lists for fork captures (`vlog_lower_fork`) and SVA/procedural sampled-value history (`g->past`/`g->proc_past`), eliminating pointer-hash ASLR JIT cache misses on OpenTitan UVM designs (`ot-kmac` `162 -> 2`, `ot-aes` `148 -> 2`).
  - Keep `m->has_verilog` false for pure-VHDL designs with VHDL RTL islands by moving the flag from `x_sv_island_begin` to `x_sv_island_finish` gated on `!rt_island_is_vhdl(handle)`, re-enabling the `fast_proc_delta` shortcut and skipping `sv_poll_end_cycle`/`model_eval_comb`.
  - Add C intrinsics for `NVC.TEXT_UTIL.INT_TO_STRING` (two-digit table formatting, `INT64_MIN`-safe) and `STD.TEXTIO.WRITE(LINE, STRING, SIDE, WIDTH)` (`vhdl_textio_intrin1`).
- Runtime:
  - Harden runtime memory/threading, RTL island, and JIT stability (audit batch 1A): align `mspace_new` base to `MSPACE_SLAB_ALIGN` and guard `size == 0` underflow, negative/overflowing `mspace_alloc_array`/`mspace_alloc_flex`, `mspace_gc_locked` division-by-zero when `freelines == 0`, and non-x86 `in_alloc` ordering; set `SA_ONSTACK`, clear `stack_limit[id]` on thread exit, retry `sem_timedwait` on `EINTR`, scan the SysV x86-64 red zone during GC, and fix Win32 `DuplicateHandle` / `SuspendThread` / `ResumeThread` error sentinels; preserve `isl->n_psls > 0` in `island_ff_enqueue_dom`, prepare all dirty-cluster islands for MT calls and flush port mirrors, forward `rt_island_vpi_put`/`rt_island_vpi_release_slice` for `svsim`-owned nets, and reject non-zero `svcore` offsets in `bind_verilog_external_name`; guard `jit_do_lscan` flags index `f->nregs`, preserve flag-setting `J_ADD`/`J_SUB` in LVN, guard `irgen_funnel_word` shift-by-64, fix `irgen_op_package_scope` slot 1, fix `ffi_closure_size(0)` underflow, `ffi_return_string("")`, and thread-safe `strtok_r` + `store_release` in `jit_bind_foreign`; fix `asm_movsx` REX/ModRM register order and 8-bit `asm_mul`/`asm_imul`/`asm_idiv` encodings in `jit-x86.c`; and fix unsigned shift carry in `vec2_asr`.
  - Harden simulation kernel, SVA teardown, LLVM codegen, and JIT concurrency (audit batch 1B): advance `n = n->chain` in `get_forcing_value`; replace negative-timestamp null-transaction encoding with `WAVEFORM_NULL_BIT` in `sched_disconnect`/`update_driver`/`insert_transaction`/`clone_source`; preserve `old->disconnected` and skip `split_value` on null waveforms in `clone_source`; make `deferq_run` re-entrancy safe by swapping queues; check `count * size` overflow in `init_signal_in_scope`; set `m->has_verilog` in `x_sv_island_begin` and check `svsim`/`svcore` for postponed delta requests; guard `packed_can_fast_direct` against island/svsim/observed/VPI/external-read signals and `mixed_bridge_release` for packed `MIXED_BRIDGE_INT` signals; free `sv_nba_pending` `mptr_t` roots and add `sva_free_all()` teardown in `model_free`; avoid cached pointers across `realloc` in `pd_cval_copy_slice`; fix `LLVM_EXP_OVERFLOW_S8`/`U8` `.i8` names and symmetric `nounwind`, clamp `JIT_SZ_UNSPEC` in `cgen_macro_exp`, OR-accumulate `xo` in `cgen_exp_overflow_body`, fix `FUNC_ATTR_PRESERVE_FP` index `-1`, perform 64-bit bounds checks in `cgen_tlab_alloc_body`, replace `nounwind` with `uwtable` on `LLVM_TLAB_ALLOC`/`LLVM_MSPACE_ALLOC`, coerce `cgen_macro_unpack` args and zero-extend `JIT_VALUE_HANDLE` in `cgen_op_send`, and publish `f->relocs` with `store_release`; initialize `tlab` fields before `store_release(&j->live_tlabs, lt)` (paired with `load_acquire` in `jit_mark_cb`), guard `tlab_alloc` wraparound and zero-size `jit_null_tlab`, use `load_acquire(&(f->linktab))` in `jit_get_frame_slot`, promote concurrently mutated `jit_func_t` flags out of shared bitfields; fix negative `memmem` length in `code_emit_got` and publish code spans only after `code_blob_finalise`; use `size_t` in `cmp_bytes_sse41`, fix `hash_new` bitmap allocation precedence, and synchronize `prof_ranges` in `rt_prof_register_code`/`rt_prof_report`.
  - Guard `INT_MIN / -1` constant folding in `jit_lvn_div` and `mir_build_div`, guard negative constant exponents in `jit_lvn_exp` and `ipow_safe`, preserve IEEE-754 `NaN`/`Inf` and signed-zero semantics in `mir_build_add_op`/`mir_build_sub_op`, and use `llabs()` for 64-bit differences in `vlog-lower.c` and `jit-dpi.c` (`mir_div_min1`, `jit_exp_neg1`, `mir_real_sub_nan1`).
- Runtime: add zero-overhead-when-off statistical profiler `nvc -r --profile[=FILE]` using a 1 kHz async-signal-safe `SIGPROF` sampler and JIT code-range table (`src/rt/prof.c`) with `dladdr` runtime symbol fallback, category breakdown (`vhdl`, `sv`, `svcore`, `svsim`, `island`, `sva`, `runtime`), top-20 hotspot report, `.json` and folded flamegraph (`.folded`) output formats, and concise `NVC_MT_PROFILE` / `NVC_CRV_STATS` summary integration (`rt_prof_vhdl1`, `rt_prof_sv1`).
- Coverage: add `--cover-export --format=lcov` (`COV_EXPORT_LCOV`) emitting standard LCOV tracefiles (`TN:`/`SF:`/`DA:`/`LF:`/`LH:`/`BRDA:`/`BRF:`/`BRH:`/`end_of_record`) for VHDL, SystemVerilog, and merged `.ncdb` databases, and wire `--exclude-file` into `--cover-export` so LCOV, Cobertura, XML, and JSON exports honor waived coverage exclusions (`cover_lcov1`).
- Windows & `svcore` soundness fixes:
  - Keep `DIV`/`MOD` and out-of-bounds `EXTRACT` 4-state in `core_bc` lowering, require `oob_zero` for 2-state `MEM_RD`, and harden `NOOPT` flags (`svcore_s164_1`).
  - Fix Windows MSYS2 CLANG64 stability: emit register-preserving veneers for out-of-range `REL32`/`PC32` calls, fix PE `.pdata` unwinding, handle overflow retry and temp-path fallbacks, avoid `fatal_win32` recursion in `term_init` when stdout is `NUL`, pair `xcalloc_aligned` with `xfree_aligned`, and guard `inout` init / lazy MT budget / LUT pre-probe order.

## nvc-sv 0.31.0 - 2026-12-25
- SystemVerilog: accelerate eligible single-clock, local-variable-free, liveness-free, call-free concurrent SVA assertions, assumptions, `cover property`, and `cover sequence` directives by precompiling them via the shared backend-neutral SVA automaton engine (`src/formal/sva-automaton.c`) into compact `MIR_OP_CONST_BYTES` DFA transition tables stepped in fixed-size bitvectors (for layered DAG automata) or exact per-state multiplicity counts (for cyclic/diamond automata), and fuse inline DFA execution directly into the RTL islands (`--sv-engine=islands`), `svsim` (`--sv-engine=fast`), and `svcore` (`--sv-engine=core`/`auto`) engines — retiring synthetic `$postponed_a`/`$tick_sync`/`$disable_watch` helpers inside `svcore`, bypassing `sva_batch`/`sva_tick()` on quiet/passing/continuing ticks, and waking kernel action processes only when an action or failure fires — with `NVC_SVA_DFA=0` fallback toggle and full parity on overlapping multiplicity, vacuity, `disable iff`, `$past`/`$rose`/`$fell`/`$stable`/`$changed`, `$assertcontrol`, coverage, and end-of-simulation flush (`sva_dfa1`, `sva_dfa_engines1`).
- Formal synthesis: add RTLIL monitor emission for SymbiYosys (`--emit-formal-rtlil` and `--emit-formal-sv`) covering SystemVerilog concurrent `assert`/`assume`/`cover`/`restrict` properties and VHDL PSL directives, multi-clock SVA via global `$ff` edge pulses, SVA local variables via static bounded K-slot duplication or verified `--formal-lv-slots=M` hardware pools (Pass S live-range splitting into M4 automata, V1 lowest-free out-of-order pool, V3 in-order FIFO pool, mandatory `$assert(!lv_pool_overflow)`, zero `$anyseq`/`$anyconst`), full SVA LTL and PSL liveness/strong fairness via Buchi/co-Buchi tableaux, and procedural concurrent assertions in `always`/`always_ff` blocks with extracted `if`/`else-if`/`else`/`case`/`casez`/`casex` path guards, inferred clocks (including multi-event reset sensitivity and clocking `iff`) and default/explicit `disable iff` (`formalgen1`, `formalmc1`, `formallvar1`, `formallvar2`, `formallive1`, `formalpsllive1`, `formalproc1`).

## nvc-sv 0.30.3 - 2026-12-25
- Library format changed: reanalyse libraries compiled with an earlier version (OSVVM, VUnit, UVVM, UVM, vendor libraries).  SystemVerilog units now persist class member visibility (`local`/`protected`) and `--sv-std` revision flags; libraries analysed by 0.30.2 now report the usual "should be reanalysed" error instead of failing with spurious visibility diagnostics on parameterized class specialization (`vlog_class_pkg_vis1`).
- SystemVerilog: add `--sv-std={2005,2009,2012,2017,2023}` (also accepting `1800-YYYY`, default `2023`) as a global or `-a` analysis option, syncing default `.sv`/`.svh` keywords when `--keywords` is omitted, gating revision-specific syntax (IEEE 1800-2023 `union soft`, class `:final`, method `:initial`/`:extends`/`:final`, type parameter restrictions, array `map()`, plus 1800-2012/2009 constructs), and stamping each analysed unit so mixed-standard units coexist in a single library with per-unit `always_comb` unpacked-array/memory sensitivity (`svstd1`).
- SystemVerilog: allow instance-array bit-slicing of packed struct, packed union, and enum ports (`vlog_inst_array_packed1`), defer constant folding of enum members with parameter-dependent values (`vlog_enum_param_dim1`), and guard `vlog_symtab_display_scope()` on unnamed scopes such as `for` loops and constraint `foreach` blocks (`vlog_inline_enum_scope1`).
- SystemVerilog: avoid inline-unrolling fixed unpacked arrays larger than 32 elements in the `%p` formatter (`vlog_pfmt_large_arr1`) and cap module/checker instance-array elaboration at 65,536 elements (`vlog_inst_array_max1`) to prevent analysis and elaboration hangs on oversized declarations.
- SystemVerilog: reject illegal constructs that previously crashed during analysis or runtime: `type()` on `void` (`vlog_type_void_err1`), non-signal clocking block targets (`vlog_clocking_sig_err1`), `vectored`/`scalared` nets with typedef/struct data types (`vlog_vectored_typedef1`), `fork` blocks and class allocations in constant functions (`vlog_const_func_err1`), `this`/`super` in static class property initializers (`vlog_static_this_err1`), `chandle` in continuous assignments, event expressions, and untagged unions (`vlog_chandle_err1`), automatic variables in non-blocking intra-assignment event controls (`vlog_nba_auto_event_err1`), invalid string, conversion, and assertion-control system task/function arguments (`vlog_systf_str_err1`, `vlog_conv_sysfn_err1`, `vlog_assertctl_err1`), and `void` function calls used as value expressions (`vlog_void_call_expr_err1`), plus defensive NULL guards on `vpiStringVal` in VPI system tasks and functions.
- SystemVerilog: add IEEE 1800-2023 support for `ref static` subroutine arguments (`vlog_ref_static1`), `+/-` and `+%-` tolerance range operators in `inside` and coverpoint bins (`vlog_inside_tol1`), class constructor `default` argument forwarding with duplicate-name checking (`vlog_ctor_default_arg1`, `vlog_ctor_default_dup_err1`), and `with (item, idx)` array iterator index renaming alongside `item.index()` calls (`vlog_iter_index_rename1`).
- SystemVerilog: expand IEEE 1800-2017/2023 compatibility: support procedural lvalue assignment patterns (untyped, typed, nested, named struct/index keys, NBA, and constant functions; `vlog_lvalue_pattern1`), assignment patterns inside static casts, `type()`, and parenthesized contexts (`vlog_pat_cast_type1`), `$typename`, conversion, and bit-vector system functions in constant expressions (`vlog_const_sysfn1`), `$bits()` static shapes on casts and sampled value functions (`vlog_bits_cast_past1`), `chandle`/`event`/virtual-interface associative array keys (`vlog_assoc_handle_key1`), `wait_order` statements (`vlog_wait_order1`), fixed unpacked array `nettype`s with scoped resolution functions (`vlog_nettype_arr_scope1`), packed dimensions on `typedef enum` base types (`vlog_enum_typedef_dim1`), `interconnect` net `alias` statements rejecting mixed interconnect/regular aliases (`vlog_alias_interconnect1`), generate constructs and continuous assignments in `program` blocks (`vlog_program_gen1`), labeled single-item generate blocks (`vlog_gen_label_assert1`), comma-separated type/value parameter port lists (`vlog_typeparam_comma1`), unnamed arguments in `extern` class method prototypes (`vlog_class_proto_unnamed1`), `disable soft` on rand array `size()` in constraints (`vlog_disable_soft_size1`), optional `endprimitive : name` labels (`vlog_udp_endlabel1`), and `min:typ:max` `$timeskew`/`$fullskew` flag arguments (`vlog_timeskew_mtm1`).
- SystemVerilog: enforce LRM semantic diagnostics rejecting automatic variables and non-static `ref` arguments in `$monitor`/`$strobe` and non-static `ref` arguments in `fork...join_none` statements (`vlog_ref_lifetime_err1`), uninitialized non-instance `const` variables (`vlog_const_init_err1`), and unset type parameters without defaults (`vlog_typeparam_nodef_err1`).
- SystemVerilog: expand IEEE 1800 semantic and elaboration diagnostics across types, parameters, interfaces, ports, classes, constraints, coverage, subroutines, statements, expressions, built-in methods, system tasks/functions, format strings, specify/UDP blocks, packages, and SVA assertions (`vlog_type_checks_err1`, `vlog_param_enum_err1`, `vlog_vif_iface_err1`, `vlog_modport_checks_err1`, `vlog_port_checks_err1`, `vlog_class_ctor_vis_err1`, `vlog_class_method_err1`, `vlog_cons_cov_err1`, `vlog_subr_checks_err1`, `vlog_stmt_ctx_err1`, `vlog_stmt_timing_err1`, `vlog_expr_checks_err1`, `vlog_builtin_meth_err1`, `vlog_systf_checks_err1`, `vlog_fmt_checks_err1`, `vlog_elab_task_err1`, `vlog_specify_udp_err1`, `vlog_lookup_hier_err1`, `vlog_sva_checks_err1`).
- SystemVerilog: resolve wildcard port connections (`.*`) across enclosing generate blocks (innermost scope first) and allow local declarations appearing after `.*` when a port has no default value while preserving default-value and package-import ordering (`vlog_wildcard_gen1`).

## nvc-sv 0.30.2 - 2026-12-24
- VHDL: predefined arithmetic, relational, `minimum`/`maximum`, type conversion, and `'pos` expressions on user-defined integer types with narrow or unsigned storage representations now evaluate in a wide signed base type (32-bit, or 64-bit for VHDL-2019 / wider bounds) per IEEE 1076 5.2.3.1, fixing overflow/wraparound in intermediate expressions such as VESTS `tc523`/`tc524` while preserving compact storage and subtype range checks (`intbase1`, `intbase2`).
- VHDL: long concatenation chains (`&`) are now flattened iteratively in linear time and memory during local simplification, fixing quadratic memory exhaustion on 16k-element string concatenations (GHDL `issue3002`; `concat_long1`).
- VHDL runtime: unwind nested scopes in `create_scope()` when scope initialization aborts on a fatal diagnostic, preventing a debug assertion failure and detached scopes (`bigrec1`).
- VPI: resolve constant `for-generate` and instance-array indices (`[idx]`) across arbitrary hierarchy depth in `vpi_memory_alias()` for hierarchical `$readmemh`/`$readmemb`/`$writememh` (`svreadmemhier3`).
- VPI: set `model_procs_started()` only after delta-0 processes execute so zero-delay `vpiInertialDelay`/`vpiTransportDelay` puts from pre-process time-0 callbacks (`cbNextSimTime` as well as `cbStartOfSimulation`) defer consistently to `cbReadWriteSynch` (`vpi_t0sched2`).
- VPI: treat string literal and `string` variable arguments to `$finish` (e.g. `$finish("DONE")`) as diagnostic notes with exit status 0 instead of converting ASCII bytes into a non-zero exit code (`vlog_finish_str1`).
- VPI: support the `%l`/`%L` library binding format specifier (`<library>.<module>`, IEEE 1800-2017 21.2.1.1 Table 21-2) and byte-wise hexadecimal formatting for `%x`/`%h` on `string` variables (`vlog_fmt_lib1`).
- SystemVerilog: topologically order forward-declared packages (including package-to-package `pkg::item` dependencies, `endpackage : name` labels, `` `include `` wrappers, and multi-file `-a` invocations) while preserving preprocessor locations, macros, and per-file `.v`/`.sv` keyword modes (`vlog_fwd_pkg1`).
- SystemVerilog: dynamic array and queue assignment patterns now support constant index keys and `default:` items (including `new[n]('{...})` sizing and aggregate defaults), bounded queue typed patterns clamp to `bound + 1`, and unpacked array concatenations convert elements when splicing arrays of a different element type (`vlog_dynpat1`).
- SystemVerilog: unpacked structure array members now accept non-pattern unpacked array initializers, and opposite-direction or fixed-size unpacked arrays used as elements of typedef-array patterns copy left-to-right instead of broadcasting as scalar defaults (`vlog_struct_arrmem1`).
- SystemVerilog: conditional expressions (`?:`) whose operands are unpacked arrays of `real` now lower as merged dynamic buffers (preserving IEEE 1800-2017 11.4.11 `x`/`z` merging; `vlog_cond_real_arr1`), and conditional string-literal format strings (`c ? "a" : "b"`) passed to display/formatting system tasks lower as strings with `x`/`z` merging (`vlog_cond_fmt1`).
- SystemVerilog: array query system functions (`$size`, `$left`, `$right`, `$low`, `$high`, `$dimensions`, `$unpacked_dimensions`) now support references to a function's implicit return variable (`V_FUNC_DECL`), including in constant functions and generate loops (`vlog_func_query1`).
- SystemVerilog: resolve bare generic class self-references to the default specialization per IEEE 1800-2017 8.25.1 (`vlog_class_self_default1`), register classes on enclosing packages/containers before parsing their bodies (`vlog_class_pkg_self1`), rebind earlier method prototype types to later class-local typedefs (`vlog_class_fwd_typedef1`), and escape quotes and backslashes in generated class `%p` helpers for escaped property identifiers (`vlog_class_escaped1`).
- SystemVerilog: support interface-port typedefs on generic interfaces (`vlog_iface_generic_typedef1`), type-parameterized virtual interface member types (`vlog_vif_typeparam2`), deferred `T::member` class-scope type lookups with distinct anonymous struct/union/enum specialization keys (`vlog_typeparam_class_scope1`), and hierarchical struct/union parameter member references across generate blocks (`vlog_hier_gen_struct_param1`).
- SystemVerilog: support modport export tasks and functions (`task port.name`; `vlog_modport_export1`), coverpoint method access (`cg.cp.get_inst_coverage()`) and self-named coverpoint labels without shadowing (`vlog_cov_label_method1`), non-ANSI implicit ports merged with later typed declarations (`vlog_nonansi_struct_port1`), and forward `$unit` subroutine calls and chained method calls (`vlog_unit_fwd_call1`).
- Library storage: hash encoded design-unit file names exceeding 192 bytes to avoid filesystem `NAME_MAX` limits while preserving existing library format compatibility (`vlog_longname1`).
- PSL: accept inline clocks on `always`, `never`, and `eventually!` directives (including `abort`/`sync_abort`/`async_abort` forms) without requiring a `default clock` declaration (`psl_inner_clock1`, `psl_inner_clock2`, fixing GHDL `issue2669` and the VUnit FIFO example).
- SystemVerilog: prevent collapsing 2-state/4-state output ports onto mismatched actuals and coerce 4-state output port values to 2-state when driving 2-state actuals (`vlog_port_2state_collapse1`).
- SystemVerilog: splice typedef unpacked arrays (function returns and typed assignment patterns) in unpacked array concatenations (`vlog_unpacked_concat_splice1`), and support multi-dimensional fixed unpacked arrays of queues, dynamic arrays, and associative arrays in indexing, `foreach` loops, and conversions to/from nested queues and dynamic arrays including ternary expressions and `output`/`inout` ports (`vlog_multidim_queue_foreach1`, `vlog_unpacked_to_queue_nested1`).
- SystemVerilog: support unpacked array, queue, and dynamic array keys (and structs containing them) in associative arrays, untyped aggregate pattern keys, index-type cast context for integral keys, recursive `default` element patterns, and `%p` formatting of wildcard associative arrays (`vlog_assoc_agg_key1`, `vlog_assoc_wildcard_pfmt1`).
- SystemVerilog: support `unique()`/`unique_index()` without a `with` clause on arrays of unpacked structs or class handles, wide (`>64`-bit) integral array reductions, and `0` results for empty `product()`/`and()` reductions (`vlog_assoc_method_agg1`).
- SystemVerilog: scan module-local class declarations (including covergroup wrappers) for external reads and writes in the RTL islands engine so signals sampled by coverpoints or class methods stay observable across all engines (`svcov_island1`).
- SystemVerilog: support multi-dimensional unpacked array and interface array port slicing (including single-element instance arrays, partially indexed rows, trailing slices, and streaming-concatenation slices) and `ref` module ports for memory-held variable types such as `string` (`vlog_inst_array_port1`, `vlog_ref_port1`).
- SystemVerilog: allocate persistent static storage for formal arguments of static tasks and static function input ports (including hierarchical `func.arg` references), unwind intra-assignment blocking delays on `disable`, support cross-instance hierarchical `disable` of named blocks and forks, and avoid running newly spawned fork processes after `$finish` (`vlog_static_task_args1`, `vlog_static_func_port1`, `vlog_disable_intra1`, `vlog_disable_hier1`, `vlog_fork_finish1`).
- SystemVerilog: support vector rise/fall/turn-off continuous assignment delays, fix inertial reject limits for cascaded assign/net delays and net-declaration-assignment delays, and split `#N` delay integers from adjacent based literals in the lexer (`vlog_vec_delay1`, `vlog_net_delay1`, `vlog_parse_delay1`).
- SystemVerilog: support inline packed arrays of packed structs and unions, IEEE 1800-2023 `union soft [packed]` soft packed unions (rejecting default member values on packed unions), and `restrict property` concurrent/procedural assertions (ignored in simulation; `vlog_packed_struct_arr1`, `vlog_soft_packed_union1`, `vlog_restrict_prop1`).
- SystemVerilog: defer parameter- and generate-dependent part-select direction checks to a post-fold elaboration pass (skipping dead parameter-guarded branches and unsized queue/dynamic-array slices) and strip trailing whitespace on macro actual arguments while preserving token pasting across macro expansions (`vlog_part_select_param1`, `vlog_part_select_param2`, `vlog_queue_slice_dir1`, `vlog_pp_paste_ws1`).
- SystemVerilog: support `wire real`, `tri real`, and `uwire real` (plus `shortreal`/`realtime`) nets as an intentional compatibility extension beyond IEEE 1800-2017 6.7.1 (which restricts built-in net types to 4-state integral types unless using a user-defined `nettype`), superseding the 0.30.0 `sorry` diagnostic so mixed-signal/Verilog-AMS-adjacent and Icarus-style testbenches with real-valued continuous assignments, `force`/`release`, and net ports run cleanly while multiple continuous drivers on unresolved real nets and wired-logic/supply real nets remain rejected (`vlog_wire_real1`).
- SystemVerilog: support `$typename` on virtual interfaces (IEEE 1800-2017 20.6.1, including modports and parameterized interfaces) and `%0p` formatting of virtual-interface handles (`vlog_typename_vif1`).
- DPI-C: support fixed-size unpacked array arguments (`input`, `output`, `inout`) on exported SystemVerilog subroutines (`svdpiexp_unpack1`).
- Constrained random: support array and struct-array element targets in `solve ... before` constraints, support multi-dimensional fixed unpacked arrays and partial-indexed array-slice equality/inequality in `std::randomize`, and reject non-integral/non-string associative-array keys inside constraint expressions (`crv_solve_before_array1`, `crv_std_array_index1`).
- MIR: free superseded `UNIT_GENERATED` entries in `mir_defer()` when a lazily lowered constant-folded unit is re-deferred with a new AST object, fixing a memory leak under LeakSanitizer.

## nvc-sv 0.30.1 - 2026-12-23
- SystemVerilog: call `vlog_lower_net_signal()` instead of `vlog_lower_net_decl()` in `vlog_lower_inout_nets()` so child `inout` net initializers are emitted inside the child instance instead of deferred in the parent block (`vlog_inout_net_init1`).
- SystemVerilog: propagate reverse dependencies across cycles in `object_copy_mark()` during module instantiation copying so mutually-referencing declarations stay in the copied arena (`vlog_net_cycle_copy1`).
- SystemVerilog: apply IEEE 1800 width/signedness extension and >64-bit bail-out in `vlog-island.c`'s `gen_eval_const()` so `svsim` generate evaluation matches elaboration (`vlog_island_gen_cmp1`).
- SystemVerilog: allow continuous assignments (including drive-strength forms such as `assign (weak0, weak1)`) to `input`/`inout` net ports (`input`, `input wire`, `input logic`, `input integer`, `input time`, ANSI and non-ANSI) while continuing to reject variable input ports such as `input reg`, `input var`, `input int`, `input bit`, and `input real`; handle `DT_TIME` in `trans_type()`, and preserve net resolution and prevent parent-variable aliasing across kernel, islands/`svsim`, and `svcore` (`vlog_input_net_assign1`, `vlog_input_int_time_net1`).
- SystemVerilog: defer constant folding of `V_CAST_TYPE` casts on parameter-dependent typedefs and untyped `localparam` shapes until their target type is resolved (`vlog_cast_typedef_param1`).
- SystemVerilog: guard `x_sv_fork_disable*` helpers when no simulation process is active (such as during constant-function or static-initializer evaluation; `vlog_constfunc_disable1`).
- SystemVerilog: defer `type(intf_port.member)` until interface ports are bound (`vlog_type_iface_member1`, fixing `t_param_type6`) and support concatenation output terminals on single gate primitive instances (`vlog_gate_concat1`).
- SystemVerilog: under `--2state=all` with RTL islands, skip unpublished `RT_ISIG_RESET_LATE` sources during reset direct-pull and sync broken direct-link readers from their kernel signals while `late_pending` is set (`vlog_2state_t0_direct_late1`, fixing `S1T-2s` seed 332).
- SDF: allow uninitialized `z` sources in the time-0 `z` -> `x` module-path/SDF delay bypass (`pd_t0_z2x_skip_delay()` and `svsim_t0_z2x_skip_delay()`) while preserving delays for known `0`/`1` sources (`vlog_path_t0_z2x`, fixing `S1P` s909, `S1D` s505, `br_gh1248`, `sdf_interconnect3`).
- Waveforms: commit output parameters only on success in `fst_port_source()` (preventing stale port offsets on 3D/4D packed slices from causing out-of-bounds reads in `svcore` fallback, fixing `veer` wave aliasing/OOB), generalise multi-dimensional packed-array port dumping, and dump ports connected to packed struct and union member selects (`wavevlogport6`, `wavevlogport7`).
- VPI: report `integer` and `time` nets (`input integer`, `input time`, `wire integer`, `wire time`) as `vpiIntegerNet` and `vpiTimeNet` per IEEE 1800-2017 37.16, format `vpiObjTypeVal` as `vpiIntVal`/`vpiTimeVal`, and yield all net subtypes from `vpi_iterate(vpiNet, ...)` (`vpi_int_time_net1`).
- VPI: format bare `real` and `realtime` arguments in `$display`/`$write` with `%#.6g`, write `x` for underscore-only numeric `$value$plusargs` inputs, and write associative arrays in `$writememh`/`$writememb` with `@addr` markers and ascending/descending ranges (`vlog_display_real1`, `vlog_plusargs_underscore1`, `vlog_writemem_assoc1`, `vlog_writemem_assoc2`).
- JIT: validate two-hex-digit cache shard directory names via `is_cache_shard_dir()` (skipping non-hex entries such as `..` during shard scans) and guard `jit_cache_store()` against shutdown while serializing it with cache clear.

## nvc-sv 0.30.0 - 2026-12-21
- SystemVerilog: evaluate kernel concurrent assertions in the Observed region (after active/NBA deltas settle and before Reactive/Postponed, in declaration order) so a `disable iff` reset settling in a later delta of the same time step suppresses the attempt (matching engine-owned C-cones and fixing `HummingbirdV2-E203` under `core` and `--rtl-islands=off`; `sva_disable_obs1`).
- SystemVerilog: keep the last resolved `(net, bit)` pair in `svcore`'s `opt_resolve_signal_bit()` and `resolve_signal_bit()` when walking `EXTRACT`/`ZEXT`/`CONCAT`/`PART_INSERT` stops before reaching `CORE_OP_NET_RD`, fixing out-of-range async reset/clock bit indices such as `aon_io_moff_corerst[3]` on `HummingbirdV2-E203` (`svcore_rst_bit1`).
- SystemVerilog: handle `CORE_OP_MEM_RD` in `svcore`'s `prehash_vert_d2()` by hashing the memory's dimensions and address vertex instead of indexing `r->verts` with the memory's net ID (`v->a`), fixing a segmentation fault when elaborating designs such as `HummingbirdV2-E203` (`svcore_prehash_mem1`).
- VPI: unwrap packed element typedefs in `build_select()` for net arrays as well as variable arrays so elements of packed arrays of structs, unions, and enums on `input` net ports keep `vpiStructVar`, `vpiUnionVar`, and `vpiEnumVar` (while plain packed vector typedefs stay `vpiNet`; `vpi_packed_net1`).
- SystemVerilog: check `vlog_has_ident()` before comparing struct/union identifiers in `resolve_inst_pattern()`, fixing a debug assertion in `vlog_param_override_pat1` on anonymous packed struct/union parameters.
- SDF: release `path_nodes` on the `VLOG_SDFVAL_PATCH_UID` early return in `vlog_leaf_build_port_stage()` (fixing a 64-byte leak in `sdf_call4` and `vlog_sdf_late` under ASan/LSan) and combine thunked condition bitmask bits with `mir_build_add()` instead of boolean `mir_build_or()` in `vlog_lower_path_cond_deferred()`.
- SDF: apply delayed `$sdf_annotate` calls (inside `initial` blocks after a delay or event control) when executed instead of at elaboration, persisting resolved path-stage patch records onto the elaborated `V_SYS_TCALL` so separate `-e`/`-r` runs retain unspecified transitions on partial overrides across all four SV engine modes (`vlog_sdf_late`).
- SDF: settle `z` -> `x` transitions immediately during time-0 initialization in `RT_PD_KIND_NET` and path delay stages, so chained `INTERCONNECT`/`IOPATH` stages driven by uninitialized `reg` values report `x` at `t=0` instead of `z` while still delaying settled `0`/`1` initial values and post-init transitions (`vlog_sdf_ic_x0`).
- SDF: preserve explicit parenthesis grouping and operator precedence when matching `COND` expressions against Verilog specify conditions, so differently associated expressions such as `(a && b) && c` and `a && (b && c)` no longer overwrite each other (`vlog_sdf_cond_group`).
- SDF: preserve escaped dots and backslashes (`\.`, `\\`) in SDF hierarchy paths and Verilog `T_HIER` unit keys (for both `.` and `/` dividers), so escaped instance/port names such as `\a.b` no longer collide with nested hierarchy paths `a.b` during annotation, elaboration, or simulation (`vlog_sdf_escaped`).
- SystemVerilog: implemented IEEE 1800-2017 16.13 multi-clock assertions and sequences (`##1`/`##0` clock boundaries, `|->`/`|=>`/`#-#`/`#=#`, property `and`/`or`/`implies`/`iff`, `if`/`else`, `disable iff`, same-clock `throughout`, local variable flow across clock boundaries, simultaneous clock edges, and LRM diagnostics for illegal cross-clock operators and empty-match subsequences; `svamulticlk1`, `svamulticlk2`, `svamulticlk3`, `svamulticlk_err1`).
- SystemVerilog: `$coverage_control`, `$coverage_get_max`, `$coverage_get`, `$coverage_merge`, and `$coverage_save` (IEEE 1800-2017 20.14 / 40.3.2) are now registered (returning `SV_COV_NOCOV`), bare `$root` is accepted as a coverage scope argument, and `$set_coverage_db_name` / `$load_coverage_db` read and merge existing coverage databases (emitting a warning instead of a fatal error when coverage collection is inactive or the file is missing; `svcovapi1`).
- SystemVerilog: `$printtimescale` / `$timeunit` / `$timeprecision` now resolve hierarchical instance paths rooted at uninstantiated top-level modules analyzed into `work` (`svprinttimescale_hier1`).
- Scan: `--scan --symbols` now emits `type` for SystemVerilog variables, nets, and task/function ports, emits `type`/`detail` on struct/union fields for chained member completion, and scopes inline anonymous struct/union members under `<container>.<name>`.
- VHDL: skip analysis-time `case` / matching `case` bounds checking when `--relaxed` accepts globally static choices referencing generics, instead of aborting with a fatal constant-folding error (`case19`).
- SystemVerilog: sparse unpacked arrays (`--sparse-threshold` / `NVC_SPARSE_THRESHOLD`) now support `package` and `$unit` scope variables (including cross-module imports, `pkg::`/`$unit::` qualified access, package/`$unit` subroutines, rewritten `$unit` namespaces with hierarchical references, multi-dimensional arrays, and constant `'{default: c}` initialisers), and `vlog_add_local_var()` reports a clean `sorry` diagnostic instead of crashing when a non-sparse unpacked array exceeds the 32-bit byte limit (`vlog_sparse_m6_pkg`).
- Scan: `--scan --symbols` now preserves VHDL extended identifiers (leading `\`) in call references and SystemVerilog escaped identifiers (including numeric names such as `\0 ` and embedded dots) during symbol extraction.
- SystemVerilog: resolve `svcore` `always @` time-zero sensitivity guards through direct `CORE_OP_NET_RD` copy chains to `CORE_NET_INPUT | CORE_NET_WRITABLE` statement-level cut-point inputs in `port_copy_source()`, so delayed events (including unchanged `z`->`z` driver updates) fire the guard (`core_cutpoint_astar`).
- SystemVerilog: restart `svcore` step gating immediately from word 0 when a step sets a backward edge (`chg_back` / `step_back`), preventing self-reading sequential UDPs and latches whose consumers span multiple step-mask words from evaluating with mixed old/new state (`core_udp_stepback`).
- SystemVerilog: preserve the existing struct/union type of assignment-pattern parameter overrides (including references to packed struct parameters and explicitly typed struct pattern literals) when bound to a parameter of a different type kind such as `logic [Width-1:0]`, preventing elaboration from failing with `missing variable for V_VAR_DECL` (`vlog_param_struct_pat1`).
- Coverage: skip creating root cover instances and scopes for IEEE 1735 protected SystemVerilog packages/classes unless coverage visibility is granted, preventing empty protected `<scope>` entries from leaking into exported XML (`vlog_cover_expr`).
- SystemVerilog: keep `tri0`/`tri1` output ports in the kernel in `svsim` so drive strength forwarded through `vlog_lower_net_port_copy()` is preserved, and disqualify continuous assignments with non-strong drive strengths in `svcore` so `%v` retains strengths such as `weak0`/`weak1` (`vlog_tri_resolve1`, `vlog_str_hier1`).
- Performance: store `svcore` region descriptor blobs directly with a new `MIR_OP_CONST_BYTES` opcode instead of expanding them into per-word `mir_const()` nodes, prebuild descriptors and release `core_region_t` graph/schedule arenas right after emission/precompile, and reset `svcore` design state before persisting `.elab.mir` (cutting `ice40-pico-net` elaboration peak RSS 526 → 442 MB and `ice40-neorv-net` 374 → 333 MB while slightly reducing run instructions and RSS).
- Performance: add a lock-free fast path in `loc_is_protected()` / `loc_file_is_protected()` / `loc_outer_loc()` / `loc_rights_id()` / `loc_path_is_protected()` when no IEEE 1735 protected files are loaded, eliminating the global `loc_lock` convoy during parallel MIR persistence (~3× faster SystemVerilog elaboration).
- SystemVerilog: disabling a named `begin` block now kills `join_none` child processes launched by the calling process inside that block (without affecting other instances), and disabling a named `fork` inside an automatic task now disables concurrent invocations of that fork in the same scope (IEEE 1800-2023 9.6.2).
- SystemVerilog: queue concatenations of nested queues/arrays (such as `Base[$][$]` with `Impl[$]` or `int[$][$]` with `int[2]`) now treat array elements of the element type as single elements instead of flattening them.
- SystemVerilog: `` `unconnected_drive pull0|pull1 `` and `` `nounconnected_drive `` now apply `pulldown`/`pullup` drivers to unconnected input and inout ports (IEEE 1800-2023 22.9).
- SystemVerilog: `$isunbounded` now returns a 1-bit unsigned `bit`, `type(type(...))` parses cleanly, `V_CAST_TYPEREF` defers folding on type parameters, `vlog_type_signature()` canonicalizes predefined integer types and associative array key types, array locator methods return `<elem>$[$]` from `$typename`, `$dimensions` counts associative array dimensions, `$` is signed in queue slice bounds, and single-rule `randsequence` productions honour zero weights.
- SystemVerilog: `` `line `` directives now override `` `__FILE__ `` and `` `__LINE__ `` within the current file scope (IEEE 1800-2023 22.12).
- SystemVerilog: under `--2state=all`/`--2state-time0`, RTL islands now apply blocking deposits at time-zero delta 0 immediately (matching `--rtl-islands=off` when reset-triggered `always_ff` blocks sample kernel `always @*` outputs) and mark fused `vlog_always_time0_2state` `always @*` blocks as reset-late / `RT_ISLAND_RESET_COMB0`.
- Verilog coverage: free per-declaration `toggle_info_t` entries inside `body_tags_t.toggle` when `vlog_cover_set_db()` resets the cached body map, fixing LeakSanitizer leaks on mixed-language coverage runs (`mixedcover3`, `mixed_assert_cov1`).
- SystemVerilog: bit-stream casts now support multi-dimensional fixed-size unpacked arrays and unpacked-array-to-integral casts (IEEE 1800-2017 6.24.3), equivalent unpacked array casts of `real` and class handles no longer enter the bit-stream path, and array query functions (`$left`, `$right`, etc.) accept type-cast expressions.
- SystemVerilog: virtual interface arrays now accept hierarchical references to whole interface arrays, ascending and descending 1D slices, multi-dimensional interface arrays, and whole interface arrays passed as method or constructor arguments.
- SystemVerilog: method calls on virtual interfaces whose name matches an array method (such as `sum` or `min`) now parse a single-identifier argument as a normal argument instead of an array iterator variable.
- SystemVerilog: `$sscanf`/`$fscanf` now exclude underscores from floating-point conversions (IEEE 1800-2017 Table 21-7) and honour maximum field widths and `*` assignment suppression (21.3.4.3).
- SystemVerilog: `$fclose` of a multi-channel descriptor now stops any active `$fmonitor` whose mask includes a closed channel bit, preventing stale output when `$fopen` reuses that bit.
- SDF: `INTERCONNECT` records whose load is an output port of the enclosing instance (scalar or bit-selected) are now annotated and applied as output net delay stages instead of being rejected as missing input ports.
- SystemVerilog: `%v` strength formatting on hierarchical references to nets and net ports now resolves the target net via VPI so actual drive strengths are preserved instead of reporting `St0`/`St1`.
- SystemVerilog: `nmos`/`pmos`/`rnmos`/`rpmos`/`cmos`/`rcmos` now preserve input net drive strength, apply IEEE 1800-2017 Table 28-8 resistive strength reduction, and pass a `z` data input as `z` regardless of control (IEEE 1800-2017 28.7, Table 28-6; `vlog_mos_z1`, PR #3), `bufif`/`notif` emit ambiguous strengths (`StL`/`StH`) for unknown enables, and `resolve_wire` tracks unambiguous vs possible strengths (28.11-28.12). Sources using MOS switches must be analysed again.
- SystemVerilog: hierarchical `force`/`release` on an input net port connected to a variable no longer collapses the port onto the variable (IEEE 1800-2017 23.3.3), preventing `release` from corrupting the variable to `x`.
- SystemVerilog: streaming concatenations now support non-blocking assignment targets (including unpacked struct and fixed-size array elements), type and size casts of streams (right-padding wider targets per IEEE 1800-2017 6.24.1/11.4.14), and `$bits(T'(expr))` slice sizes.
- SystemVerilog: output module ports can now connect to streaming concatenation targets (including unpacked structs, arrays, and dynamic selects), and `$bits(T)` now evaluates the full bit width for unpacked struct typedefs (including nested typedef members) instead of folding to `0`.
- SystemVerilog: unpacked array concatenations now splice constant array parameters/localparams, slices (ascending, descending, parameter-bounded, package-scoped), and default-filled pattern arrays element by element (IEEE 1800-2017 10.10).
- SystemVerilog: fill-literal defaults (`'0`, `'1`, etc.) on parameters typed by a dependent type parameter (such as `parameter type T = logic [W4-1:0], parameter T val = '0`) now preserve the declared vector width both inside the module and via hierarchical references.
- SystemVerilog: `localparam type` and class-scoped typedefs passed to child type parameters now resolve cleanly through `V_REF` in `trans_type()`, `vlog_size64()`, and `vlog_type_info()`.
- SystemVerilog: parameterized class specialization keys now evaluate dependent vector widths via `spec_type_width()` instead of using an unfolded `vlog_size()` of 0, preventing distinct specializations such as `type_base#(logic [12:0])` and `type_base#(logic [16:0])` from colliding.
- SystemVerilog: assignment-pattern parameter overrides now work in `defparam`, parameterized classes (including unpacked array parameter dimensions), and dependent packed struct module parameters.
- SystemVerilog: ANSI unpacked array module ports now accept untyped assignment-pattern default initializers (such as `input [31:0] x[0:1] = '{1, 2}`).
- SystemVerilog: data-type keys (`int:`, `shortint:`, etc.) in unpacked structure assignment patterns now recurse into nested structures per IEEE 1800-2017 10.9.2.
- SystemVerilog: `default disable iff` and `default clocking` are now scoped to modules, programs, and generate blocks (no leakage out of generate blocks), forward `default disable iff` declarations apply to earlier assertions in the same scope, and `$inferred_disable` is now supported (IEEE 1800-2017 16.15.6).
- SystemVerilog: delayed timing-check copies now reuse/clone only the signal reference across multiple checks instead of cloning the underlying `V_NET_DECL` (which caused `missing variable for V_NET_DECL` on the second timing check).
- SystemVerilog: wildcard associative arrays (`[*]`) now pack string-literal keys big-endian into the offset key instead of failing JIT codegen with an unhandled uarray cast.
- SystemVerilog: `posedge`/`negedge`/`edge` event triggers on unpacked multi-bit vectors now observe the LSB rather than the MSB (IEEE 1800-2017 9.4.2).
- SystemVerilog: constant indexed part-selects (`+:`, `-:`) on constant concatenations now lower instead of failing with `sorry, only a constant select can be taken from a constant concatenation`.
- SystemVerilog: RTL island partitioning (`partition_islands`) now keeps atomic groups together when splitting an oversized connected component (> `NVC_ISLAND_MAX_NODES` = 8000 nodes): generate-template siblings (`from_gen`/`orig_stmt`), co-writers of multi-driver signals, and all users of `is_gen_local` signals stay in the same island instead of being sliced across islands and ejected as `IPROC_EJ_TOO_LARGE` / `IPROC_EJ_MULTI_DRIVER_TARGET`.  Fixes `ibex_pmp` (24,822 nodes across 880 processes), which previously ejected 879/880 processes (`too_large=277`, `multi_driver_target=602`) even though `--dump-islands` (flat mode) showed `880/881`, and now fuses 880/881 into 4 cluster-packed islands per instance (`riscv_arithmetic_basic_test.1`: 340.39G -> 194.32G instructions, 38.76s -> 21.35s task-clock; `riscv_reset_test.1`: 322.65G -> 293.69G instructions, -9.0%).
- SystemVerilog: `--sv-engine=core` now supports statement-level cut points for delayed continuous assignments (`assign #d target = expr;`), procedural `assign`/`deassign` (and `force`/`release` on local variables), and delayed `always` / `initial` processes (including intra-assignment delays and standalone `always #d`), ejecting only those statements into the cell's observer block and keeping the rest of the cell (such as synchronous FFs and combinational logic) inside the `core` region with exact kernel override and delay semantics.  Pulls all 1,279 FFs and 22 `RAM64M` cells of `nl-pico` (`cut=1301 -> 0`, `out=3841 -> 1386`, 704 -> 994 cyc/s), all 96 FFs and 3 RAM cells of `nl-simple` (`cut=191 -> 92`, `out=518 -> 200`, 32.6k -> 61.6k cyc/s), and all 17 FFs of `nl-dsp-nospec` into `core`.  Also preserves time-zero `CORE_INIT_NET_X` semantics for variables driven directly by writable cut-point net inputs so `always @` guards do not fire spuriously on `x`/`z` at time 0.
- SystemVerilog: `--sv-engine=core` with `--wave` now records changed state words directly at write sites (combinational partitions including shared slot-mapped units and SCC loops, latches, async-reset banks, FF commits, input ingestion, and writable/forced boundary updates) into a deduplicated per-region dirty list and bitmap (`wdirty_bmap` / `wdirty_list`), flushing only the marked words instead of scanning all nets of each executed step (1.168x fewer `MAIN instructions:u` on `c906h@wave`, 1.039x on `veer@wave`, and 0.09% delta on non-wave `c906cm` with compiled code untouched when `--wave` is inactive).  `NVC_SVCORE_WAVE_DIRTY=0` disables write-site dirty marking when debugging.
- SystemVerilog: `disable` of a named block, task, or named fork from another process now cleanly stops processes waiting inside `semaphore::get()` or `mailbox::get()`, gives back their semaphore ticket or mailbox waiter slot, and kills grandchild forked processes spawned inside a disabled named fork (IEEE 1800-2017 9.6.2).  Fixes three root causes: `g->wait_gs` was not set while lowering `V_METHOD_CALL`, `vlog_lower_mailbox_wait()` ran `vlog_wait_resume()` before `__sv_mailbox_resumed` (and `x_sv_mailbox_resumed()` did not decrement `wait_count` on disable), and `x_sv_sem_resumed()` checked `t->marked` which `sv_task_note_run()` had already cleared before resuming the process.
- SystemVerilog: real-typed nets (`wire real`) now fail with a clean `"sorry"` error instead of warning and silently evaluating to `0` (IEEE 1800-2017 6.7.1; use a user-defined `nettype` for real nets).
- SystemVerilog: the first port of an ANSI port list without a direction (such as `module m(logic a);` or `module m([3:0] a);`) now defaults to `inout` instead of `input` per IEEE 1800-2017 23.2.2.3.
- SystemVerilog: hierarchical references to packed-struct assignment-pattern parameters (such as `bus.CFG.id_bits`) and unpacked array parameters (including pattern-valued, concatenated, and non-zero-based bounds such as `sub.VAL[i]`, `bus.ARR[0]`) now work instead of failing with `cannot handle V_PATTERN_EXPR in vlog_lower_select`.
- SystemVerilog: sparse unpacked arrays (`--sparse-threshold` / `NVC_SPARSE_THRESHOLD`) Phase 2 (M2 + M3) lifts the main 0.29.0 disqualifiers: multi-dimensional fixed-size unpacked arrays (linearised row-major 64-bit indexing, recursive VPI by-index handles, and innermost-row `$readmem*`/`$writemem*`), constant `'{default: c}` declaration initialisers (including nested multi-D defaults, applied lazily per allocated page with zero eager allocation), hierarchical element reads/writes, continuous-assignment/`always_comb`/`always_latch`/`input`-port/`@(mem[i])`/`wait` element uses via the polled memory path (including rewriting synthetic `always_comb` whole-array sensitivities without AST allocation), wide (>64-bit) 2-state and 4-state integral elements and wide packed structs (page-owned word buffers avoiding GC pointers in sparse pages, dedicated `__sv_sparse_store_wide`/`__sv_sparse_nba_wide` paths, VPI, HDL backdoor, and `$readmem*`/`$writemem*`), and `real`/`shortreal` elements (plus fixing constant out-of-range/X reads of `real` unpacked arrays to return `0.0` instead of `NaN` per IEEE 1800-2017 Table 7-1).
- Performance: trimmed per-call and per-event runtime overhead across netlist and RTL simulations by combining `silent`/`fold_limit` into a single `force_interp` flag checked first in `jit_call_entry()`, using zero-extending typed loads in `copy_value_small()` on little-endian targets, and packing `skip_comb`/`t0_suppress_event` into a single `wakeup_filter` byte in `wakeup_one()` (`nl-dsp` -1.09G / -0.74% MAIN instructions, `mt` -0.47G / -0.60%).
- Verilog coverage: `--cover=expression` (and `--cover=all`) now emits `COV_ITEM_EXPRESSION` bins for Verilog/SystemVerilog boolean, logical (`&&`, `||`, `!`), relational/equality (`==`, `!=`, `===`, `!==`, `==?`, `!=?`, `<`, `<=`, `>`, `>=`), 1-bit bitwise (`&`, `|`, `^`, `~^`, `~&`, `~|`), and unary reduction expressions across modules, generate blocks, continuous `assign`/net declaration assignments, `always_comb`/`always_ff`, `if`, `?:`, `while`, `for`, `case` conditions, functions, tasks, packages, and classes, respecting short-circuiting, 4-state `x`/`z` operands, `// coverage off`/`on` pragmas, and IEEE 1735 protected units across all simulation engines (`auto`, `islands`, `fast`, `core`), `-e`/`-r` persistence, `--cover-merge`, `--cover-report`, and XML/Cobertura exports.
- VHDL: individual association of several elements of a homogeneous 1-D array signal parameter in a subprogram call (such as `asgn(o(1) => a, o(0) => b)`) is now supported in processes, concurrent procedure calls and concurrent signal assignments, for constrained and unconstrained arrays and `in`/`out`/`inout` modes.
- VHDL: a `force in` through an external name inside a package subprogram now keeps the targeted input port apart from its actual signal during port collapsing, so the force no longer changes the actual signal.
- VHDL: predefined relational operators (`=`, `/=`, `<`, `<=`, `>`, `>=`) and `minimum`/`maximum` no longer range-check operands against the constrained subtype, matching the base-type semantics of arithmetic operators and IEEE 1076.
- VHDL: component specifications in configuration specifications and component configurations now accept selected component names (such as `pkg.comp` or `work.pkg.comp`), and `all`/`others` specifications match instances by component declaration reference even when qualified differently.
- VHDL RTL islands: added sliced / sub-offset direct-wire forwarding (`RT_ISIG_STD_LOGIC9` 1D vectors across Mode B, Mode A, and mixed Mode A/B islands, toggled by `NVC_ISLAND_DIRECT_SLICE=0`), including contiguous slice coalescing, full-coverage validation and cascading `island_break_direct_link` for multi-source sliced targets, tiered cycle-breaking so sliced wires never displace existing full direct wires, a zero-growth 48-byte `rt_island_direct_desc_t`, and a split `island_propagate_direct_comb_guarded` source-change guard with per-slice diff skipping.  Eliminates all `src-sliced` rejections on NEORV32 (28 -> 0) and Microwatt (3 -> 0), reduces NEORV32 `reader-sub-range` (8 -> 2) and `reader-shape-mismatch` (17 -> 4), increases `DIRECT` wires from 328/357 to 340/484 readers, and cuts NEORV32 kernel wakes by 623k (-5.4%), `sync_in` by 623k (-7.9%), `out_call` by 488k (-9.1%), deposits by 430k (-11.8%), and cluster passes by 38%.

## nvc-sv 0.29.0 - 2026-12-19
- Verilog coverage: `--cover=statement,branch` now collects statement and branch coverage inside SystemVerilog package functions and tasks, `$unit` subroutines and classes, module-scoped classes, package-scoped classes (constructors, instance/static methods, nested classes, `fork` blocks), and parameterised class specialisations across all simulation engines (`auto`, `islands`, `fast`, `core`), persisting across separate `-e`/`-r` runs and exporting to XML and HTML reports while respecting `cover_should_emit_scope()` for IEEE 1735 protected units and skipping compiler-synthesised `%p` helper methods.
- VHDL: record fields whose subtype is a resolved array subtype driven by multiple processes (including fields at non-zero offsets and inside arrays of records) now call the resolution function with the field's own scope size and offset instead of the enclosing record's scope.
- VHDL: relative external names in instance port maps (including `^` upward paths and synthetic inertial actuals such as `not <<signal s : bit>>`) now resolve from the enclosing architecture instead of the instantiated entity (IEEE 1076-2008 8.7).
- VHDL: names through two levels of package generics (such as `q.p.x` or `p.p.k`, including when the intermediate generic package has no declarations of its own) now map nested generic package declarations and generics to the actual instantiated package instead of failing during elaboration.
- SystemVerilog: the conditional operator with an x or z condition (IEEE 1800-2017 11.4.11) now also handles unpacked unions (both tagged and untagged, including those lowered with `VLOG_F_UNPACKED_VIEW` — returning the default value of the union's first member per Table 7-1 when they differ) and unpacked structures containing class handles, dynamic arrays, queues, or associative arrays (including pool-indexed AVL-tree associative arrays, flattened to sorted order for comparison, yielding `null` or empty arrays on mismatch).
- SystemVerilog: hierarchical references inside methods of classes declared at compilation-unit scope (`$unit`) and inside `$unit` subroutines now bind against the elaborated design instead of stopping with `"unbound hierarchical reference"`: elaboration copies and rewrites each referenced `V_NAMESPACE` that contains unbound hierarchical references and attaches it to the `T_ELAB` unit, and lowering, `svsim_plan`, `vlog_find_const_vars`, and `--sv-engine=core` all consult it.  `vlog_bind_hier_flags()` now also reuses `vlog_instance_hops()` so specialised classes and `$unit` scopes (which have no enclosing instance frame) pass a null lexical context instead of emitting an out-of-range context upref.
- SystemVerilog: `defparam` now accepts a simple local parameter name of the enclosing module (`defparam c = 2'd2;`), and `import pkg::*` resolves a package declared later in the same file by parsing packages in the file before units that follow an `import`.
- SystemVerilog: constant evaluation now enforces a loop iteration limit (4,194,304 backedges) and reports a clean error instead of hanging on non-terminating constant functions; real operands in concatenations and `$typename`/`$sformatf` in arithmetic/bitwise/shift/logical operators are rejected with semantic errors; unused `event` formals of checkers bound to edge expressions no longer fail an assertion when lowering (duplicate declaration matching now advances past matched entries); and non-ANSI output port variables whose initialiser references a net or variable of the module defer their initialiser into the instance unit instead of failing elaboration.
- SystemVerilog: files read from `@file` lists and `--files` are registered as superseded before the first file is parsed, just like positional command-line files, so re-analysing over an existing work library with forward references across listed files no longer reports `depends on an obsolete version`.
- IEEE 1735 v1 & v2 encrypted IP: added clean-room decryption and visibility enforcement for VHDL (`` `protect ``, `.vhdp`) and Verilog/SystemVerilog (`` `pragma protect `` / `` `protect ``, `.vp`/`.svp`) backed by optional static `libmbedcrypto` (mbedTLS 3.x, `--with-mbedtls` / `--enable-static-mbedtls`).  Supports `aes128-cbc`, `aes192-cbc`, `aes256-cbc`, `3des-cbc`, `des-cbc` (one-time deprecation note), `rsa` (PKCS#1 v1.5) and `rsa-oaep` (SHA-256/SHA-1), `sha256`/`sha512`/`sha1`/`md5` digests, and `base64`/`uuencode`/`raw` encodings.  User-supplied keys are loaded via repeatable global `--protect-key=PATH` (bare `.pem`/`.key` auto-match, directory scan, or TOML key manifest with `private_key` or `symmetric_key_hex`), `NVC_PROTECT_KEYS`, and optional `NVC_PROTECT_PASSPHRASE`; no built-in keys are shipped.  Decrypted buffers stay in memory with opaque `loc_file_t` tracking (zeroized on pop), `--preprocess` passes envelopes verbatim, `--dump` refuses protected units, and strict black-box visibility (ports and explicit `viewport` entries visible, internals hidden unless permitted by `rights_block`) is enforced across diagnostics, FST/waveforms, VPI (`vpiProtected == 1`), UVM HDL backdoor, VHPI, DAP/WCP extensions, and coverage.
- Verilog coverage: `--cover=fsm-state` now collects state coverage (`COV_ITEM_STATE`) for Verilog/SystemVerilog FSM state registers (both `enum` and `localparam` binary/one-hot encodings) across all simulation engines, ignoring `x`/`z` states and exporting `BIN_STATE.<name>` bins to XML and HTML reports.
- SystemVerilog: associative arrays with integral, class, wildcard or string keys now use a GC-safe pool-indexed AVL tree inside the array's backing allocation, so inserting and deleting keys in descending or random order runs in O(log n) time instead of copying the whole array (200,000 descending inserts and 100,000 deletes run in well under a second); `struct` and wide (>64-bit) keys keep the sorted-array layout, and `foreach`/equality/array methods flatten to an immutable sorted snapshot.
- SystemVerilog: bit-stream casts between unpacked structures (including fixed-size unpacked array members) and integral or unpacked array types now work (IEEE 1800-2017 6.24.3), as do streaming concatenations targeting unpacked structures, streaming a dynamic array of strings (`{>>{as}}`), and nested streaming unpack targets (`{>>{{<<8{a}}}} = v`).
- VPI: `vpi_iterate()` on a scope now handles `vpiForeignInst` and `vpiInstance` (matching top-level `vpi_iterate(vpiInstance, NULL)`), so mixed-language hierarchies containing VHDL entities instantiated beneath Verilog modules can be traversed with `vpiForeignInst`/`vpiInstance` in addition to `vpiInternalScope` and `vpi_handle_by_name()`.
- SystemVerilog: `input logic` and `input wire logic` ports (without an explicit `var` or `reg` keyword) are now nets (`wire`) per IEEE 1800-2017 23.2.2.3 instead of variables, so weak drive strength (`'H'`/`'L'` from VHDL or weak drivers on pure-SystemVerilog vector ports) is preserved on the port and its bit-selects (`%v` shows `We1`/`We0` instead of `St1`/`St0`).  Explicit `input var logic` ports remain variables.  In `vlog_lower_net_signal`, huge unpacked array net ports are deferred during elaboration until the sparse array plan runs, so disqualified huge arrays keep their two-location sorry diagnostic.
- SystemVerilog: automatic and block variables captured by `fork ... join_none` and `fork ... join_any` (including directly inside `initial` and `always` blocks) now always share a GC-boxed lifetime across parent, children, and nested forks (IEEE 1800-2017 6.21, 9.3.2), removing the line-number and write-detection heuristic.  Loop variables read directly by forked children see the shared updated value, per-iteration `automatic` copies declared inside the loop or fork get their own box, and parent writes on the same line, prior lines in later iterations, or through `output`/`ref` arguments and method calls (`push_back`, `delete`) are all visible to children.
- SystemVerilog: clocking blocks now wait for the clocking event on `##0` when it has not yet occurred in the current time step (and apply `cb.x <= ##0 v` inline so subsequent drives override it), sample `input #0` in the Observed region, handle package-variable clocks in `cb.x <= ##N v` when the clocking event is still pending in the same time step, re-drive the same value onto a clocking output after a procedural override via a per-output drive tick, isolate pending clocking drives from `disable fork` and `wait fork`, and resolve clocking block signals through hierarchical `typedef virtual` interface references.
- SystemVerilog: `wand`/`triand` and `wor`/`trior` resolution now follows IEEE 1800-2017 Tables 6-3 and 6-4 when one driver is `x` (`triand(1, x)` is `x`, `trior(0, x)` is `x`, instead of forcing `0`/`1`).  Port declarations also preserve their net type (`tri0`, `tri1`, `triand`, `trior`, etc.) instead of turning into `wire`, and `tri0`/`tri1`/`supply0`/`supply1` output net ports pass their drive strength through to the connected parent net so strong parent drivers override pulls instead of colliding to `x`.
- SystemVerilog: a `.*` wildcard port connection in a `bind` directive now connects to ports and declarations of the target module even when the target module is declared later in the same file (IEEE 1800-2017 23.11); previously those declarations were skipped by the same-file declaration-order check used for normal module instantiations.
- Constrained random: `NVC_CRV_DEBUG=1` and `NVC_CRV_DEBUG=2` now print `<file>:<line>` (instead of bare line numbers) for failing constraints and unsatisfiable-core entries when source locations are available, matching the default `conflicting constraint at <file>:<line>:` diagnostics.
- SystemVerilog: `rand_mode()` now supports classes with more than 64 `rand`/`randc` properties (including inherited properties across 64-bit word boundaries) instead of stopping with a sorry after the first 64.
- SystemVerilog: a process killed while it waits in `get` of a semaphore (by `disable fork` or `kill()`) gives up its place in the queue of waiting requests: the requests behind it are served when keys are put back, and `try_get` succeeds again once no request waits.  The requests behind it waited for ever, also when the killed process had already been woken by a `put` but had not yet run.
- SystemVerilog: large fixed-size unpacked arrays of integral elements (up to 64 bits per element) can now use sparse page-table storage (`--sparse-threshold=BITS` / `NVC_SPARSE_THRESHOLD`, default 64 Mbit; `0` disables) instead of dense signals, allocating 1024-element pages on first write so multi-gigabit testbench memories run in a few megabytes, including `$readmemh`/`$readmemb`, `$writememh`/`$writememb`, VPI by-index / lazy-iterator access, and UVM HDL backdoor (`uvm_hdl_check_path`/`uvm_hdl_read`/`uvm_hdl_deposit`); `--wave` skips sparse arrays with a warning and `--stats` reports `sparse:<arrays>/<pages>p/<MB>`.

## nvc-sv 0.28.0 - 2026-12-18
- Runtime: copying or splitting an inline waveform value smaller than 8 bytes no longer reads past the source buffer or leaves stale bytes in the upper bytes of `rt_value_t`, which could make inertial pulse rejection (`insert_transaction`) miscompare equal values (observed as time shifts in SDF `PATHPULSE` schedules and sliced VHDL inertial drivers in non-ASan builds).
- JIT: exiting a simulation while an async LLVM JIT worker is still compiling no longer frees the MIR context and unit registry underneath the worker or lets `exit()` run `fbuf_cleanup` and libLLVM C++ static destructors before `_Exit()`; this fixed intermittent segmentation faults (and rare LLVM code-selection errors) after `$finish` on designs with slow background compiles.
- SystemVerilog: with `--sv-engine=islands` (and `auto` when it uses islands), a kernel `always @(...)` block reading a net driven by an island no longer runs at time 0 when the island drives an all-unknown (`x`/`z`) 4-state value or all-zero 2-state value: continuous assignments reading variables of explicit `always @(...)` / `always @*` blocks settle before time 0, and time-0 unknown island outputs update storage and non-event readers without waking event-waiting processes, matching `--rtl-islands=off`, `--sv-engine=fast` and `--sv-engine=core` (IEEE 1800-2017 9.4.2).
- SystemVerilog: in the fast engine (`--sv-engine=fast`, or `auto` when it picks it) a variable of a child instance read by a hierarchical name from a module body shared by several instances (`assign held = child.cnt_q == 3;`, with the child a different specialisation in each instance) is kept in every specialisation; the run stopped at time zero with "has no variable cnt_q" (OpenTitan chip_earlgrey, the Ibex core with its lockstep copy).
- SystemVerilog: writing a new key above every existing key of an associative array appends it in place; loading a program byte by byte into a memory model (`logic [7:0] mem[logic [31:0]]`) took time quadratic in its size (200,000 entries 21 s, now 0.02 s).
- SystemVerilog: an unpacked array port connected to a hierarchical name (`.rd(ifc.arr)`), a conditional expression of arrays or another expression that is not a plain name passes every element of the array in both directions; only the first element was driven, with the value of the last element, and the others stayed x (found by the Ibex instruction cache UVM bench, whose tag and data RAM read ports are interface members).
- SystemVerilog: a parameter of a dynamic array or queue type whose value is an unpacked array concatenation (`parameter bit [11:0] P[] = {12'h0, 12'h4};`) holds those elements; reading an element or using the parameter as the set of `inside` crashed ("cannot convert value kind 0 to address") or gave wrong results.
- SystemVerilog: an unbased unsized literal such as `'1` connected to an input net port of an instance that the fast engine runs sets every bit of the port; it was extended with zeros (`8'b00000001`).
- SystemVerilog: in RTL islands and the fast engine, a select with a genvar index of a parameter with several packed dimensions in a loop generate block (`q[P[k]]` with `parameter logic [3:0][1:0] P`) picks the element of the parameter instead of one bit of it, and a genvar-indexed bit of a parameter counts from the declared range of the parameter; the generate blocks computed wrong values.
- SystemVerilog: `%p` of a conditional expression of unpacked arrays (`$display("%p", c ? a : b)`) shows the elements; it printed them as one number.
- SystemVerilog: a member of an unpacked structure set by an assignment pattern (`s = '{1, inner};`) holds a copy of a structure, string, queue or array value; it referred to the variable it was read from, so a later change of either changed both.
- SystemVerilog: an automatic variable of an unpacked array type declared with a typedef and initialised from a module array (`automatic arr_t a = b;`) gets the elements of that array; they were garbage, and an array of reals stopped with "unhandled cast".  The same holds when the value is a conditional expression of arrays, also in an assignment.
- SystemVerilog: an `always_comb` or `always_latch` block wakes up when a value read by the initial value of an automatic array variable declared in it changes (`automatic logic [3:0] t [2] = a;`); such reads were left out of its implicit sensitivity list.
- SystemVerilog: the conditional operator with an x or z condition on unpacked structures, on arrays, dynamic arrays and queues of them, and on multi-dimensional arrays of strings combines the operands per IEEE 1800-2017 11.4.11 in every engine: equal values are kept and a structure that differs is the default value of its type (x for four-state members, 0, 0.0 or an empty string for the others); it chose the second operand.
- SystemVerilog: a conditional expression of class handles compared with a handle or `null` (`(c ? h1 : h2) == h1`) compares the handles; it was evaluated as a vector, so the comparison was false, or with a `null` operand stopped with "the type of this null handle cannot be determined".
- SystemVerilog: the conditional operator with unpacked array operands is computed per IEEE 1800-2017 11.4.11 in every engine: a known condition chooses one array (a comparison such as `(c ? a : b) == a` compared only the width of one element, and arrays of reals took a wrong value), and an x or z condition combines the arrays element by element, keeping equal elements and giving the others the default of the element type (x, 0, 0.0 or an empty string) instead of merging the bits or choosing the second array.  Dynamic arrays and queues follow the same rule (an empty array when the sizes differ), and so do `real`, `string` and class handle operands, which give 0.0, "" or null when they differ.
- SystemVerilog: a conditional expression whose operands have the same packed structure or union type is evaluated at the width of that type when the context is narrower (`r[8 +: 16] <= (c ? st : st) >> 1;`); it was evaluated at the width of the context in every engine but `--sv-engine=core`.
- SystemVerilog: a signed literal wider than 64 bits in an unsigned expression (`u | 65'sb1...1` with `u` unsigned) is zero extended to the width of the expression (IEEE 1800-2017 11.8.2); it was sign extended in every engine but `--sv-engine=core`.
- SystemVerilog: a clocking block input or inout whose signal is an unpacked array (`logic [3:0] a [2]; clocking cb ...; input a;`) is sampled as a whole; it was rejected with "cannot assign scalar value to unpacked array" (IEEE 1800-2017 14.3).
- Verilog: after a unit with an error, the units which follow it in the same `-a` command are still checked and visible to each other, so a package analysed after the error no longer gives "no package named" and parse errors in the units which import it.
- SystemVerilog: a covergroup whose coverpoints, guards or sampling event are hierarchical names in an instance declared in the same module, constructed in the declaration of its variable (`cg cgi = new;`), works; elaboration crashed, and with `--sv-engine=core` it stopped with "missing body".  A variable initialiser that reaches such a name through a function call is now an error that says the instance has not yet been elaborated (crashed).
- SystemVerilog: a two-state member of a four-state packed structure or union (`union packed { logic [7:0] l; bit [7:0] b; }`) reads x and z bits as 0, and x and z bits written to it become 0 (IEEE 1800-2017 7.2.1, 7.3.1) in every engine, also the static `--sv-engine=core` engine; all kept the x.
- SystemVerilog: a `.*` connection of an unpacked array port to an array that the instantiating module drives only by element (`assign arr[0] = ...`) works with `--sv-engine=fast`, `core` and `auto`; elaboration stopped with "missing variable for V_VAR_DECL" (VeeR EL2).
- SystemVerilog: the set membership operator `inside` is a constant expression (IEEE 1800-2017 11.2.1), so it can be used in a generate condition, a parameter value or a range (`if (Acc inside {RW, WO})`); it gave "expression is not a constant".
- VPI: a value put with `vpiInertialDelay`, `vpiTransportDelay` or `vpiPureTransportDelay` and a zero delay before the processes of time zero started (from a `cbStartOfSimulation` callback, as cocotb starts a clock) is an event of time zero that takes effect once the processes started and the time-zero delta cycles settled: an `always @(posedge clk)` procedure sees the edge, and the value change callback of the put reads the values the design gives its nets instead of x.  A later put with `vpiNoDelay` on the same object comes after it (it was overridden by the earlier put).  `NVC_VPI_T0_SCHEDULE=0` restores the old order.
- VPI: a value put on a net (`vpi_put_value` with `vpiNoDelay` or a delay) stays until one of the drivers of the net changes value, and then the whole net takes the value of its drivers again (IEEE 1800-2017 38.34): before, only the bits whose driver value changed did, so that the net mixed bits of the value put with bits of its drivers (a cocotb `setimmediatevalue` on an output of a verilog-axi FIFO bench corrupted the data words read after it).  Every engine; wrong since 0.25.0.
- SystemVerilog: with `--sv-engine=core`, an `always @` block reading bits of a net connected to a vector variable output port (`output logic [3:0] q`) of a module left to the kernel no longer runs at time 0 when the port is first written later (IEEE 1800-2017 9.4.2).
- SystemVerilog: with `--sv-engine=fast`, an `always @(a)` block reading a net connected to a variable output port (`output logic q`) of a module left to the kernel no longer runs at time 0 when the port is first written later: the `x` the port gives the net when the simulation starts is not an event, as with `--rtl-islands=off` and `--sv-engine=core` (IEEE 1800-2017 9.4.2).
- SystemVerilog: an unpacked dimension written as a size `[N]` whose size is zero or negative in an instance (`int x[N]` with `N` overridden to 0) is an error at elaboration naming the declaration and the size (IEEE 1800-2017 7.4.2); it was taken as `[0:-1]`, two elements.  A literal `[0]` was already an error, and a branch of a generate block that is not taken is not checked.
- SystemVerilog: a parameter, local parameter, automatic variable or class property which is an unpacked array of one element (`localparam int a[1] = '{5};`) has the value of its assignment pattern: the pattern was applied bit by bit to the element, so `a[0]` read -2147483648.
- SystemVerilog: `%p` of an unpacked array whose size is set by a parameter (`int v[n]`, `parameter int p[n]`) prints the elements of the instance: an instance which overrides `n` printed as many elements as the default value of `n` gave.
- SystemVerilog: with `--sv-engine=core` (which `auto` chooses for many designs), an `always @(a or b)` block reading a net that is still `z` or `x` at time 0, such as a net connected to the output port of a cell whose continuous assignment has a delay, no longer runs at time 0; it waits for the net to change, as in the other engines (IEEE 1800-2017 9.4.2).
- SystemVerilog: an empty assignment pattern `'{}` as the default of a parameter array whose size is another parameter (`parameter int p[n] = '{}`) is accepted again at analysis: the size is only known for an instance, which may also override the array (an error since the check of `'{}` for a fixed-size target, also in this list).
- SystemVerilog: a process killed while it waits in `get` of a mailbox (by `disable fork` or `kill()`) no longer keeps a message for itself: `num()` counted one message less and `try_get` (so a UVM TLM FIFO `flush()`) left the last message in the mailbox for the next `get`.
- SystemVerilog: `uvm_hdl_read` of a parameter (`top.u.WIDTH`, also a bit or part select of it) returns its value at its declared width; it failed as if the path did not exist.  `uvm_hdl_deposit`, `uvm_hdl_force` and `uvm_hdl_release` of a parameter give an error that a parameter is a constant.
- SystemVerilog: a call of a method with a class scope from a derived class (`Base::run()` in an override of `run`) calls the implementation of that class, as `super.run()` does (IEEE 1800-2017 8.23); it was dispatched virtually back to the override, which recursed until memory ran out.
- SystemVerilog: a method call on `this` outside a class or on `super` in a class which is not derived (`this.f();` in a module) gives the error for it; analysis and `--scan` crashed after the error, so the language server got no design scan of a file with such an error.
- SystemVerilog: a conditional expression whose operands are unpacked arrays compared with another array in a `return` statement (`return (c ? a : b) === arr_t'{...};`) is no longer rejected with "invalid operands for binary expression".
- SystemVerilog: instances of an interface whose parameter is wider than 64 bits, such as a packed structure, and whose values differ only in some bits are no longer elaborated as the same specialisation (typedefs taken through the interface had the types of the other instance).
- SystemVerilog: a negated or inverted value assigned to a string (`string s = -1;`) no longer crashes.
- SystemVerilog: an unsized dimension in the base type of an enumeration (`enum logic [] {A, B}`) is an error (crashed).
- SystemVerilog: a number as the key of an assignment pattern for a structure is an error also in the value of a parameter and in the pattern for a member which is a structure (`'{in: '{a: 1, 5: 2}}`); these crashed.
- SystemVerilog: an empty assignment pattern `'{}` for a vector, structure or fixed-size unpacked array (`bit b = '{};`) is an error; it is still the empty value of a dynamic array, queue or associative array.  This crashed.
- SystemVerilog: a slice partly or wholly outside an unpacked parameter, automatic variable or class property (`A[3:2]` of `A[2:0]`) reads the default value for the missing elements and a write to them does nothing; it read outside the array (a stack overflow when folding a parameter).
- SystemVerilog: elaborating a module with interface ports as the top-level unit gives an error at the port that says an interface port cannot be left unconnected (IEEE 1800-2017 23.3.3.4) and to elaborate the module which instantiates it.
- SystemVerilog: an instance of a module whose library unit was replaced by a package of the same name, or `-e` of a package, is an error that says so (crashed).
- SystemVerilog: an event port of a module connected to a net or variable which is not an event is an error (crashed).
- SystemVerilog: an input port of the top-level module with a default value (`module top(input logic a = 1)`) takes that value; elaboration crashed.
- SystemVerilog: two nested loop generate constructs with the same genvar are an error (IEEE 1800-2017 27.4; crashed at elaboration).
- SystemVerilog: an `inout` or `ref` port of a module, interface or program with a default value (`inout logic a = 1`) is an error; an argument of a task or function of any direction can still have a default value (`ref int r = v`, IEEE 1800-2017 13.5.3).
- SystemVerilog: the initial value of a variable of a built-in type is checked as an assignment, so `chandle h = 0;` is an error (crashed at elaboration).
- SystemVerilog: a select of a port declared with an empty range (`module m([] d)`) after the error for the range no longer crashes.
- SystemVerilog: `$bits` or an array query function such as `$size` with the name of a module or instance as its argument is an error (crashed).
- SystemVerilog: a task, function or module port declared again with a different type or number of dimensions (`input [65:0] x; real x;`, a typedef or a class) is an error (crashed).
- SystemVerilog: a call in a program of a subroutine which the program does not declare is looked up in the enclosing scopes as in a module, and reported at elaboration if it is declared nowhere (crashed).
- SystemVerilog: a method call on the result of a function declared later in the module (`pick().name()`) works, and one on an undeclared function is an error (crashed).
- SystemVerilog: calling a parameter, enumeration name, net, port or variable as a task or function is an error in every place, including the expression of a `return` and the body of a `let` (these crashed).
- SystemVerilog: a loop generate construct whose genvar takes the same value twice is an error (IEEE 1800-2017 27.4) instead of running until memory is exhausted.
- SystemVerilog: a constant wider than 64 bits such as `65536'h0` can be a range bound, size or attribute value; one whose value does not fit in 64 bits gives the range size error.  Both crashed.
- SystemVerilog: a range bound with x or z bits (`[(1/0):0]`, `arr['z]`) is an error, and a range, packed array, part-select or array of instances with more than 2^31-1 elements is a "sorry" error; both crashed or ran out of memory.  A range in a generate block is checked when the block is elaborated, so a branch which is not taken may declare `logic [W-1:0]` with an unsigned `W` of 0.
- SystemVerilog: a method or constraint defined outside of its class after a module, package or program that follows the class declaration gives a "sorry" message; it crashed with a write to a stored design unit.
- SystemVerilog: a primitive whose output port is declared only with `reg` (no `output` declaration) gives an error instead of crashing.
- SystemVerilog: the variables bound by a pattern match (`matches`) in a constant expression such as a generate condition are no longer in scope after it; declarations in the generate block that followed crashed.
- SystemVerilog: an assertion control task such as `$assertcontrol` cut off at the end of the file gives a syntax error instead of crashing.
- SystemVerilog: a `let` formal argument without a name (`let f(int) = 1;`) gives an error; a use of the `let` crashed.
- SystemVerilog: a struct which holds the type that it completes through a forward typedef (`typedef t; typedef struct { t x; } t;`) gives the error "recursive typedef"; elaboration crashed on it.
- SystemVerilog: a macro whose text redefines or undefines the macro itself (`` `define D `define D 5 ``) is expanded correctly; the preprocessor read the freed text of the old definition.
- SystemVerilog: a real literal in a parameterised class no longer stops the analysis with "unhandled character 'a' in format".
- SystemVerilog: a decimal literal with a very large size (`16777216'd1`) is read in time proportional to its digits instead of hanging the analysis.
- SystemVerilog: a class with very many properties no longer makes the analysis take quadratic time while the methods behind `%p` are added.
- SystemVerilog: `foreach` over the name of a void function is reported instead of crashing the parser.
- SystemVerilog: an assignment pattern compared with a class member that is a task is an error instead of an internal error.
- SystemVerilog: a bare forward typedef completed through a type declared with it (`typedef t; typedef t u; typedef u t;`) is reported as a recursive typedef instead of crashing at elaboration.
- SystemVerilog: a covergroup with a clocking event declared in the compilation unit is reported as not supported instead of crashing the parser.
- SystemVerilog: a clocking signal whose expression names an undeclared signal (`output q = nosuch;`) is reported once instead of crashing the parser.
- SystemVerilog: a clocking block in a package or in the compilation unit is reported as not allowed there instead of crashing the parser.
- SystemVerilog: a parenthesis after `assign` or a gate keyword that does not start a drive strength is a syntax error instead of an internal error, and a single gate instance whose output terminal is a concatenation (`not ({y}, a);`) gets a "sorry, not supported".
- SystemVerilog: a DPI import declaration inside a procedural block or a subroutine is reported as not allowed there instead of crashing the parser.
- SystemVerilog: a class constructor argument without a name after a syntax error (`function new(;`) no longer crashes the parser, and an argument of a `randsequence` production without a name is reported.
- SystemVerilog: an event control or a cast with nested brackets longer than the parser can look ahead (about 2000 tokens) is parsed as an expression instead of stopping with an internal error.
- SystemVerilog: the end of the file inside a class method body or a parameterised class is reported once; the parser no longer crashes on the cut-short body.
- SystemVerilog: an enum name whose range is missing its number (`enum { s[t] }`) is a syntax error; the parser freed memory it did not own and could crash.
- VHDL: a positional array aggregate with too few or too many elements in a package that is folded during analysis is reported by the bounds checker; it could stop with an internal error first.
- VHDL: an expression with a long chain of operators (thousands of terms) is analysed in linear time; checking whether each call is static took time cubic in the length of the chain.
- VHDL: a based integer literal whose exponent makes it too large (`2#1#e992147483647`) is reported as outside the range of universal_integer; the scanner did not terminate.
- PSL: a `[` that does not start a repetition after a SERE (`{true[- ] ; b}`) is reported as a syntax error; analysis did not terminate.
- VHDL: the actuals of an incremental binding indication in a configuration (`for u : c port map (b => x); end for;`) are checked at analysis: a type or subtype name there is reported; elaboration stopped with "cannot lower reference".
- VHDL: `open` as the actual of a generic subprogram with a default (`generic map (open)`) uses the default; elaboration stopped with a fatal error.
- VHDL: an external name as the actual of a port of mode `inout` or `out` (`port map (d => <<signal .top.s : bit>>)`) no longer fails an assertion during elaboration.
- VHDL: a configuration declaration with a use clause or attribute specification before its block configuration can be elaborated and bound; elaboration failed an assertion or the binding was not found.
- VHDL: instantiating a package whose generic package is an instance of a package that has only a package generic and no declarations no longer fails an assertion.
- VHDL: an array type whose index type is not discrete (`array (real range <>)`) is reported where the index type is written, and aggregates and string literals of it no longer crash.  A string literal of an array type whose index type is a generic type (`generic (type i is (<>)); type t is array (i range <>) of character;`) is a "sorry" error; analysis stopped with a fatal error.
- VHDL: an index constraint on an access type to a constrained array, `'subtype` before VHDL-2008 of an array with an unconstrained element type, a constant whose initial value has an error, a slice of an object whose subtype names an unconstrained array type as its index range, and an index into a protected type object are reported as errors; analysis crashed or stopped with a fatal error.
- VHDL: analysis continues without crashing after these syntax errors: a block or component instantiation without a label (with a generic map or a configuration specification in scope), a configuration specification without an instance list, an architecture of an entity that does not exist, an entity aspect or selected name in a library that was not found (it stopped with "required library not found"), an attribute specification without an entity name, an interface package in a port or parameter list, and an unresolved PSL property actual.  A generic subprogram actual that is not a subprogram is reported once.
- VHDL: a case choice range whose bounds cannot be evaluated (`integer range 2**(8 - 1e10) to ...`, a negative exponent) is reported as an error; analysis crashed or stopped with "locally static range not folded".  An array subtype with fewer index constraints than dimensions no longer crashes a later attribute or static check.
- VHDL: a name that denotes a design unit, library, package or label where a value or type is needed (a range bound, `type t is range lbl;`, `p.all`, the prefix of an attribute such as `'pos` or `'succ`, an operand compared with `=`, an element of an aggregate) is reported as an invalid use of that name; analysis crashed.
- VHDL before 2008: an operand of a PSL implication in parentheses (`assert (i -> b);`) whose type is not BOOLEAN, BIT or STD_ULOGIC is reported as not a PSL Boolean; analysis stopped with a fatal error.
- VHDL: several errors no longer crash or stop analysis with a fatal error after they are reported: a disconnection specification naming a design unit or block label, a group template, attribute specification or type conversion used as a type mark or expression, an expanded name of an overloaded enumeration literal without a signature (`std.standard.'1'`, now reported as ambiguous), `postponed` before a name that is not a procedure, an external name without a path name, and a component port declared as `type`.
- VHDL-2019: a parenthesised conditional expression used as a delay or an operand (`s <= '1' after (5 ns when c else 7 ns);`) no longer fails an assertion in builds with debug checks.
- VHDL: the aggregate for a subtype with index ranges and an unconstrained element type (`type t is array (1 downto 0, 7 downto 0) of bit_vector; constant c : t := (others => (others => "01"));`) takes its index ranges from the subtype; analysis stopped with a fatal error.
- VHDL: a verification unit bound to an architecture that contains a configuration specification is analysed; it stopped with a fatal error.
- VHDL: an expanded name such as `e.t` inside an entity with a generic subprogram (`entity e is generic (type t; function f return t); port (p : e.t)`) is accepted; analysis stopped with a fatal error.
- VHDL: a generic package whose uninstantiated package does not exist, and a named generic map formal that is not a generic type of the instantiated package, are reported as errors; analysis crashed.
- VHDL: a design unit named `std` is analysed; it stopped with "cannot continue without STD.STANDARD" and a stack trace.
- VHDL-2019: a plain `unaffected` as the value of a variable assignment (`v := unaffected;`) is accepted and leaves the variable unchanged; analysis crashed.  An `unaffected` choice of a conditional variable assignment or return statement that is followed by other choices (`v := unaffected when c else x;`) now leaves the variable unchanged when its condition is true; it was dropped, so `x` was assigned.
- VHDL: an assignment, force or release whose target names something that is not an object (a design unit or a label, as in `arch <= x;` or `lbl := 1;`), and a selected assignment whose selector is such a name, are reported as an invalid use of that name; analysis crashed.
- SystemVerilog: `--sv-engine=core` with `--wave` writes the nets which only the waveform reads (no hierarchical name, observer, force, VPI access or port connection uses them) straight from the state of the engine to the FST or VCD dump instead of publishing them to kernel signals first: the main thread runs 1.2-1.5x faster with `--wave` (RISC-V cores, a netlist and an FPGA netlist; instructions 1.36-1.49x fewer), and the dump is identical.  A net which gets a reader at run time (a VPI callback or read, a late hierarchical name) goes back to the kernel path with its current value.  Memories dumped with `--dump-arrays`, ports and designs run with `--threads` above one keep the kernel path.  `NVC_WAVE_DIRECT=0` turns the direct feed off when debugging.
- `nvc-sv hello.vhd` (a file without a command) and `-r` of a unit that is not elaborated now say what to type instead of only "missing command" and "not elaborated".
- A `` `include `` of a file that is not found in the include directories is also searched in `<prefix>/share/nvc-sv/uvm-src` of a binary package, so `nvc-sv -a tb.sv -e top -r +UVM_TESTNAME=test` finds `uvm_macros.svh` without `-I`.
- The warning "found plusargs on command line but no VHPI plugin was loaded" is no longer printed for a design that contains SystemVerilog, which reads plusargs itself (every UVM run printed it).
- `nvc-sv --install osvvm` from a binary package puts the Tcllib shipped in `share/nvc-sv/tcllib` on `TCLLIBPATH` (it stopped with "OSVVM requires the Tcllib fileutil package" on a machine without Tcllib), and says clearly when `git` or `tclsh` is missing.  `--install` of OSVVM needs `git` and `tclsh`.
- SystemVerilog: an assertion with a second clocking event (`@(posedge c1) a |=> @(posedge c2) b`) is reported once, with its source line, at analysis, and the run no longer starts and exits with status 0; the message was printed three times without a location during the run and the assertion was not checked.
- VHDL: a warning from an IEEE package (for example `NUMERIC_STD.TO_INTEGER: metavalue detected`) called repeatedly from one place in the design is printed 10 times, then one note says that further ones are suppressed and the run ends with the count; a design that fed an unknown value to a counter every clock wrote a gigabyte of log in 40 seconds.  The new `--ieee-warn-limit=N` option (global or `-r`) sets the limit, 0 prints everything.  `report` and `assert` statements of the design are not limited.
- SDF: an `INTERCONNECT`, `PORT` or `NETDELAY` delay is rounded to the time precision of the module of its load, as the delays of a module are.
- SDF: a `$sdf_annotate` call after a delay or event control is still annotated at elaboration; a warning now says so instead of silently using the wrong delays.
- SDF: the module instance argument of `$sdf_annotate` is looked up as a hierarchical name, so `$sdf_annotate("f.sdf", top)` inside module `top` (or naming an enclosing instance) annotates that instance instead of a nonexistent child of it.
- SystemVerilog: `base#() v = new;` in a module is a variable declaration of the class, not an instance of a module (empty parameter value assignment).
- SystemVerilog: an external port name (`module m (.T(x))`) may equal a name declared outside the module such as a typedef.
- SystemVerilog: a parameter port list can continue with a typed parameter whose type is a typedef name (`parameter int P = 5, T typed_value = 1`).
- SystemVerilog: a net or ANSI port can be named like a type and have unpacked dimensions (`wire T [1:0];`, `input T [1:0]`) while `T [1:0] x` is still a type with packed dimensions.
- SystemVerilog: a function with an implicit return type can have the name of a type (`function U;`).
- SystemVerilog: a statement label (`CHECK: assert (1);`) may have the name of a type declared in an outer scope.
- SystemVerilog: a modport expression can name a member of a nested interface instance (`modport mp (output .w(inner.val))`); it was rejected as not a net or variable and then crashed with a write to a frozen arena.
- SystemVerilog: a slice of an array of instances can be an indexed part select (`arr[i*N +: N]`, `arr[k -: N]`) as well as a constant range.
- SystemVerilog: a `bind` directive whose target module or interface is declared later in the file (`bind target_m checker_m chk (.v(val));` before `module target_m`) binds once the file has been read instead of reporting that the target cannot be found.
- SystemVerilog: an unsized based literal with more digits than fit in 32 bits (`'h9000_0000_0000_0000_0000`, `'d123456789123456789123456789`) gets the width its digits need instead of being truncated to 32 bits with an "excess digits" warning (IEEE 1800 5.7.1).
- SystemVerilog: `export "DPI-C"` and a declaration of type `process` are accepted at compilation-unit scope.
- SystemVerilog: the initial value of a static variable in a subroutine may use an array method with a `with` clause, the iterator is not an automatic variable of the subroutine.
- SystemVerilog: `@ (*` and `)` separated by a newline is the implicit event control `@(*)`.
- SystemVerilog: a property case statement with only a default item is accepted.
- SystemVerilog: `name::f()` in a class with a method called `name` finds the class or package `name`, the method no longer hides it.
- SystemVerilog: an empty parameter value assignment `#()` after the name of a class without parameters is accepted (`class d extends base#();`).
- SystemVerilog: `this.super.m` is accepted as `super.m` (IEEE 1800 8.15).
- SystemVerilog: an ANSI UDP header accepts the initial value of a sequential output, `primitive p (output reg o = 1'b0, input i)` (IEEE 1800 29.3).
- SystemVerilog: the first ANSI port declared with a net type but no direction (`module m (wire [7:0] a, b)`) is an inout (IEEE 1800 23.2.2.3), and `output var b, c` with no data type is a `logic` variable instead of a net.
- SystemVerilog: a package or `$unit` scoped name is accepted without parentheses in an event control (`@p::e`, `@$unit::e`), a delay (`#p::D`) and an event trigger (`-> $unit::e`), as the scoped form with parentheses was already.
- SystemVerilog: a forked process ended by `process::kill()` or a disable releases a `join_any` of its fork, instead of the parent waiting for another child to finish.
- SystemVerilog: `$urandom(seed)` reinitialises the generator so the following `$urandom` calls repeat for the same seed.
- SystemVerilog: `$sscanf` and `$fscanf` with a number conversion fail on an underscore-only field instead of assigning 0 (`$sscanf("_", "%d", x)` returns -1).
- SystemVerilog: `$fclose` stops the `$fmonitor` that writes to the file, so a later `$fopen` that reuses the descriptor no longer receives its output.
- SystemVerilog: `%v` of a vector prints the strength of every bit, most significant first and joined by `_` (`We0_Pu1`), and `vpi_get_value` with `vpiStrengthVal` returns one `s_vpi_strengthval` per bit.
- SystemVerilog: `$timeformat` with a negative minimum field width treats it as 0 instead of padding the time to a huge width.
- SystemVerilog: a variable of a named block or fork can be written with the name of the block that encloses the reference (`p_named.pj`, `f.fv`); it was rejected as a hierarchical name whose prefix is not an instance.
- SystemVerilog: a one-dimensional unpacked array connected to a port of an array of instances with one element per instance is divided between the instances element by element from the left (IEEE 1800-2017 23.3.3.5); every instance was connected to the whole array ("multiple sources"). Instance arrays with several dimensions are connected to unpacked arrays of several dimensions only for vectors.
- SystemVerilog: a concatenation connected to a port of an array of instances is divided at any bit position (`mc[7:0] (.a({in[3:0], in[3:0]}))`, parts that straddle the elements, parts selected with `+:`); it reported that the parts did not match the ports.
- SystemVerilog: a value parameter of a parameterised class whose type is a package-scoped type (`class c #(parameter pf::cfg_t Cfg)`) keeps that type, so its members can be used (`Cfg.CcNumTl`); it was typed as a plain logic and rejected as not a struct.
- SystemVerilog: a modport can be selected on a virtual interface handle (`drv = cntxt.vif.active_mp;`, IEEE 1800-2017 25.9); it was reported as an unknown interface member.
- SystemVerilog: an array of interface ports connected with `.*` to an instance array of the same name (`dut DUT (.*);` with `my_ifc.slave sif[2]`) finds the elements; it reported that the port must be connected.
- SystemVerilog: the index of an element of an instance array may be a call of a constant function (`foos[identity(N-1)].a`, `.intf_inst(ifs[f()])`); it was reported as a nonconstant index.
- SystemVerilog: a function of an interface called through a virtual interface handle without parentheses (`return vif.get_status;`, IEEE 1800-2017 13.4) is a call; it was reported as an unknown interface member.
- SystemVerilog: the check that the two declarations of a non-ANSI port have the same dimensions is skipped when a bound depends on a parameter, whose value is only known per instance; it compared the default values and rejected `input [N:0] i; wire [2:0] i;` instantiated with `N=2`.
- SystemVerilog: a constant function may use `$bits` of a typedef declared in a class that depends on a class parameter (`for (int i = 0; i < $bits(word_t); i++)`); it was rejected as a non-constant user function.
- SystemVerilog: a conditional expression of two constant strings (`s != (c ? "a" : "b")`, or of two string localparams) is a string in a comparison with a string variable; it was typed integral (IEEE 1800-2017 11.4.11).
- SystemVerilog: a `defparam` value written as `min:typ:max` (`defparam i.P = 1:2:3;`) is accepted and the component is chosen by `--delay`; it was rejected as not constant.
- SystemVerilog: a property or sequence declared in a package can be used with a package scope (`assert property (@(posedge clk) pkg::p)`); it ended elaboration with an internal error.
- SystemVerilog: `$bits(pkg::type_t [3:0])` applies the packed dimensions to a type named through a package scope (IEEE 1800-2017 20.6.2); it ended elaboration with an internal error.
- SystemVerilog: a module instance declared after its use as the scope argument of a system task (`$sdf_annotate("f.sdf", inst)`, `$printtimescale(inst)`) no longer stops elaboration with an internal error.
- SystemVerilog: an unpacked array of `real` can be passed as an input, output or inout argument of a function or task (`input real a [0:3]`, IEEE 1800-2017 13.5); it was a "sorry" error.
- SystemVerilog: `-> e[k]` and `@(e[k])` on an element of an associative array of events create the entry; they used a temporary default so a wait never woke.
- SystemVerilog: `blks[1].rf[10] = v`, an element of an associative-array member of a structure held in an associative array, creates the entry `blks[1]`; it wrote to a temporary and the outer array stayed empty.
- SystemVerilog: a bit or part select of a concatenation of a single constant (`{16'h1234}[0]`) stopped with an internal error "cannot handle V_NUMBER in vlog_lower_select"; a non-constant select of it is a clean "sorry".
- SystemVerilog: `wait (!r)` of a `real` no longer stops with an internal error "cannot handle V_UNARY in vlog_lower_unary".
- SystemVerilog: a `string` used as a condition (`if (s)`, `s ? a : b`, `while (s)`) is true only when it is not empty; an empty string was true.
- SystemVerilog: `@(edge v)` on a multi-bit variable or net detects the edge on its least significant bit (IEEE 1800-2017 9.4.2); it looked at the most significant bit and so missed most edges.
- SystemVerilog: the code that the JIT workers make in the background for a static-engine unit that was only interpreted is not optimised, which costs about a third of the compile time (priming the caches of C906 and C910 hello runs: 12.8 -> 4.7 CPU minutes) and lets a C910 run with `--wave` finish its queue within `NVC_JIT_CACHE_DRAIN=300`.  A run that loads such code and calls it as often as the JIT threshold compiles the unit again the usual way, and later runs take the optimised code.
- A run whose options need another lowering of the design than the elaboration kept (`--wave` with the static SystemVerilog engine, `NVC_2STATE`, `--load`, `--access`) no longer lowers the whole design again every time: the first such run keeps its lowering in the work library next to the elaborated design and later runs with the same options load it (`elab_mir:variant` in `--stats`).  Up to four variants are kept for a design, they are removed when it is elaborated again and are checked against the elaborated design before use; `NVC_ELAB_MIR_VARIANTS=0` turns this off.  With `--stats` or `--verbose` a run now says when the lowering kept by the elaboration is not used and why (for example "the two-state mode differs (elaborated with --2state=off, run with --2state=all)").  C906 hello with `--wave`, second run: set-up 0.85 s -> 0.27 s; with `NVC_2STATE=all` given to the run only: 8.9 -> 3.8 G instructions.
- SystemVerilog: the units of the static engine that a run had to interpret are compiled into the code cache by the JIT worker threads when these have nothing else to do, so the cache fills for code that never becomes hot as well (about 40% fewer instructions for a short run of a large CPU design once the cache is warm; the cache directory grows about threefold).  Nothing waits for these compiles; `NVC_JIT_CACHE_DRAIN` finishes them at exit like the others.
- SystemVerilog: a unit of the static engine that a run calls fewer times than the JIT threshold (the four-state variants while the design settles after time zero, rarely active logic) is now taken from the code cache at its first call when the cache has it, instead of having its lowered code read back from the library and interpreted in every run.
- SystemVerilog: `--sv-engine=core` with `--wave` publishes the nets of a step that ran with a tight compare against the values published last instead of walking each net through the generic publish path, which was the largest cost of a waveform on a core region: main-thread cycles of the run fall 1.51x on the ice40 PicoRV32 netlist, 1.36x on the ice40 NEORV32 netlist, 1.25x on C906 CoreMark, 1.15x on CV32E40P and 1.03x on VeeR-EH1 compared with 0.27.0.  The run without `--wave` is unchanged.
- SystemVerilog: the fast engine dumps a port connected to a bit or part select of an element of an unpacked array (`a[i][j]`, `a[i][3:0]`), of an element of a multi-dimensional array (`m[i][j]`), of a slice of a packed multi-dimensional array (`p[i][3:0]`), or of an enumeration or packed structure port, as the core engine does; it printed a note and left the port out of the waveform.
- Documentation: with `--wave` on very large designs `--sv-engine=fast` can be faster than the default; the manual says so.
- VHDL: a conversion function between record types whose fields are signals of array type (`put_signal` of a homogeneous array field) read the wrong data and corrupted the converted values (upstream nvc, issue #1792).
- VHDL: names made visible by a `use` clause in the declarative part of an architecture or generate statement are visible in the block configuration that configures it.
- VHDL: a signal parameter given by individual association of several elements (`f (o(1) => a, o(0) => b)`) is rejected at analysis with a clear "sorry" instead of a fatal error at elaboration.
- VHDL: the error message of the matching ordering operators (`?<`, `?>`, ...) on `std_ulogic` with a `-` operand was cut to its first 7 characters.
- VHDL: TEXTIO `write` of a `boolean` gives upper case `TRUE`/`FALSE` before VHDL-2008, as the literals of the standard `boolean` type are upper case there.
- VHDL: a configuration specification without a generic map no longer needs every entity generic to have a default value at analysis: the missing generics may be given by a configuration declaration (incremental binding, LRM 7.3.2.1); a generic left without a value is reported at elaboration.
- VHDL: `T'BASE'LEFT` and the other bounds of `T'BASE` were folded to the bounds of the subtype T instead of those of its base type (also an upstream nvc bug).
- VHDL: the architecture of a direct entity instantiation (`entity work.e(arch)`) is no longer looked up at analysis, only at elaboration (LRM 7.3.2.2): it may be analysed later in the file, and re-analysing a design with a recursive instance no longer fails with a checksum error.
- VHDL: the error for a call with no matching operator or subprogram listed an argument twice when it had been tried before the others (`no matching operator "+" [universal_integer, universal_integer, universal_integer, universal_integer return TIME]` for `5 + 5`).
- VHDL: a long chain of operators that is a type error (`t <= 1 + 1 + ... + 1` for a `time` target, thousands of terms) is reported in linear time; overload resolution tried each operand again for every enclosing operator and took time quadratic in the length of the chain.
- VHDL: a long chain of operators whose calls are globally but not locally static (`constant d : time := t + t + ... + t;` with a generic `t`, or terms that are `time` literals) is checked in linear time; the locally static check walked the whole chain below each call again.
- VHDL: a signal of a resolved array subtype whose bounds are not known until elaboration (`signal s : resolve_or bit_vector(7 downto f(x))`) is resolved with whole values; the resolution function was called for each element with garbage values.
- VHDL: a named resolved subtype whose bounds are not known until elaboration (`subtype word is resolve bit_vector(31 downto f(x));`) can be used for a signal; elaboration stopped with "cannot use uarray len with non-uarray type".  A bound that divides by zero is now reported as such.
- VHDL: a subelement of an element or field of a port whose subtype is not fully constrained can be associated on its own when the subtype of that element or field is fully constrained (`port map (m(0).v => x, m(0).c => c, ...)` for `m : rec_array`); elaboration crashed.  When that subtype is not fully constrained either it is a "sorry" error.
- VHDL: a for-generate range with more than 2147483647 iterations (`for i in integer'low to 1 generate`) is an error; elaboration ran until it was killed.
- VHDL: a record aggregate whose array field value, folded during analysis, has the wrong length (`(to_signed(0, 16), to_signed(0, 17))` for a 16-bit or null-range field) is a length error; the constant was built with the wrong field type and the mismatch was not reported.
- VHDL: a variable, constant, shared variable or protected type member larger than 2 GiB (`variable mem : mem_t(0 to 2**27 - 1)` of 32-bit words) is a "sorry" error that names the object and its size, before any storage is allocated; its size was truncated to 32 bits, so the simulation crashed, reported a stack overflow or ran out of memory with a negative size.
- The `-H` size suggested when the simulation heap is exhausted is large enough for the object being allocated (a 1 GiB variable suggested `-H 2048m`, which is too small); the errors for a signal with more than 2^31 elements and for a `new` object above 4 GiB suggest a variable instead of a signal and a sparse memory model such as the OSVVM MemoryPkg.

## nvc-sv 0.27.0 - 2026-12-15
- SystemVerilog: `--sv-engine=core` evaluates a case selector and its items at their own width and sign and extends them to the common width afterwards (IEEE 1800 12.5); a signed selector expression such as `s - 4'sb0001` with a one bit signed `s` was zero-extended in the operands and a match was missed.
- SystemVerilog: a signed sized literal with x or z bits (`3'sb1xx & 8'hff`) is no longer sign-extended in an unsigned expression (IEEE 1800-2017 11.8.1); it was filled with ones.
- SystemVerilog: `--sv-engine=auto` (the default) now selects the statically-scheduled whole-design core engine (`--sv-engine=core`) for qualifying synchronous Verilog subtrees, applying per-region profitability checks (sequential state floor, post-optimisation vertex floor, non-wave external materialisation ceiling, and boundary I/O and cutout density limits; tunable with `NVC_SV_CORE_AUTO_*`) while preserving `--sv-engine=fast` and RTL islands fallback for non-admitted blocks, UVM/backdoor-heavy regions, and pure-VHDL designs.
- SystemVerilog: `--sv-engine=core` supports full observability and coexistence: waveform dumping (`--wave` FST and VCD, with dormant or conditional `$dumpvars` calls ignored unless `--wave` is active), `--access`/`--access-file`, hierarchical `force`/`release` and `$deposit` on interior signals via writable cut points, `uvm_hdl_*` backdoors, VHDL external names, coexisting read-only observer and SVA processes, and cutout child subtrees.
- SystemVerilog: `--sv-engine=core` startup and memory reductions: bit-inverted zero-initialised 4-state core memories, direct MIR interpretation for cold low-call units, lazy kernel driving-area allocation without transparent huge-page compaction on oversize slabs, cache-key-first JIT cache probes, and bulk virtual-register decoding cut primed short-run wall time and peak RSS sharply on large CPU designs.
- SystemVerilog: a waveform (FST, VCD) of several instances of one module whose output port is connected to a select of a net (`.dout(outs[j])`, `.dout({o[2:0]})`) shows each instance's own values; the ports and the nets below them were folded onto the data of the first instance (131 names on one handle in VeeR, present since at least 0.24.1). A port connected to one index of a multi-dimensional packed array is dumped as the slice of the array it is connected to.
- SystemVerilog: a continuous assignment reads the indices of the selects in front of the last select or member (`assign w = a[p][3:0]`, `assign w = s[p].hi`): in the RTL kernel (`--rtl-islands=off`) it was not woken when only `p` changed.
- SystemVerilog: `--sv-engine=core` drives x from a `buf` gate whose input is z (IEEE 1800-2017 table 28-5); it passed the z through.
- SystemVerilog: an array of gate instances (`buf b[3:0] (y, a);`, IEEE 1800-2017 28.3.5) no longer keeps its module out of a `--sv-engine=core` region as an "unsupported gate".
- SystemVerilog: `--sv-engine=core` folds the reads of a variable that only its initialiser writes (the `INIT_REG` table of a vendor LUT cell model) to the constant; on the picorv32 netlist with LUT cells the region shrinks from 849k to 294k vertices and its memory from 1.7 GB to 0.57 GB.
- SystemVerilog: `--sv-engine=core` puts a flip-flop clocked through an inverter or a polarity select (`CLK ^ NEG_CLK` of the ice40 logic cell model) in the clock domain of the clock itself, with the edge reversed for an inversion, and the flip-flops whose clock pin is unconnected in one domain; on the ice40 picorv32 netlist 6628 clock domains become 2 and 13256 flip-flop banks 6905.
- SystemVerilog: fixed an intermittent crash (SIGSEGV) of `--sv-engine=fast` at model reset on hosts whose malloc returns blocks that are only 16-byte aligned: the temporary tables of the native LUT and FF evaluators are 64-byte aligned types and are now allocated with 64-byte alignment.
- Fixed latent misaligned allocations of 64-byte aligned runtime structures (island worker pool, work queues, barriers, memory space, model threads) that could crash with compilers emitting aligned vector moves; such allocations now use an aligned allocator and debug builds assert the alignment.
- Windows: `--relative` (coverage report and Cobertura export, VCD/wave file names) names a file that does not exist as written, as on Linux, instead of making it relative to the current directory; the export of an included Verilog file no longer changes with the directory the test ran in.
- SystemVerilog: analysing a Verilog file again over a work library from an earlier analysis (`nvc -a f.sv` twice) no longer stops with `design unit depends on ... with checksum ... but the current version in the library has checksum 00000000` or `depends on an obsolete version of ...`: design units that come from a file being analysed are replaced, and the copy left in the library by the earlier run is not found by forward references to modules, interfaces and packages declared later in the file.
- Windows: `run_regr` removes the log directory of a test before running it, as on other platforms; a rerun in the same build directory no longer fails on the library left by the previous run.
- SystemVerilog: `--sv-engine=core` runs combinational and sequential user-defined primitives (IEEE 1800 29): a comb table is a mux chain, a sequential one is a self-reading state word with svsim's table (first matching row, `-` hold, z is x so a z to x change is no change, level rows at time zero, `initial` value) whose output changes in the active region; an instance holding only zero-valued `specify` paths and zero-limit timing checks (or built with `--no-specify`) stays in a core region, one with a real path delay does not.
- SystemVerilog: static-scheduled whole-design engine `--sv-engine=core` (also `NVC_SV_ENGINE=core`, and selected automatically for qualifying synchronous subtrees under `--sv-engine=auto`): flattens eligible SystemVerilog subtrees into a whole-design word-level dataflow graph, runs 4-state algebraic, constant, CSE, DCE, mux and flip-flop optimisations, splits combinational logic and flip-flop banks into JIT-IR-budgeted partitions with dirty-input gating, and emits paired speculative 2-state and exact 4-state kernels with per-partition runtime 2-state checks (falling back to exact 4-state evaluation whenever an input carries `x`/`z`, and falling back to `--sv-engine=fast` or RTL islands for ineligible subtrees). On XuanTie C906 CoreMark (4-state default), quiet primed wall time drops from 24.16 s to 12.15 s (1.99x faster, 2.09x fewer cycles, 1.53x fewer instructions) and cold compile-and-run wall time drops from 31.61 s to 15.83 s with 45% fewer JIT code bytes; with `--2state=all`, quiet primed wall time drops from 20.16 s to 7.15 s (2.82x faster, 3.31x fewer cycles).
- SystemVerilog: `--sv-engine=core` now compiles the units that were hot in an earlier run on the JIT worker threads during elaboration (`NVC_SV_CORE_PRECOMPILE=0|1|all`, default 1 = hot-only), so a warm code cache needs no compile work in the run. `NVC_SV_CORE_CENSUS=1` reports how many units are identical by content or by shape.
- Windows: the svsim hot record slab is released with the aligned free (heap corruption on every fast or core run since 0.22.0); the unit tests build and run on Windows.
- SystemVerilog: `--sv-engine=auto` chooses svsim for more designs: a subtree with 1000 or more flip-flops and at least 0.04 clock groups per flip-flop (was 0.10), and a subtree with 2000 or more eligible processes and 16384 or more bits in vectors of 256 bits or more (a cipher core). On the VeeR and AES benches this takes 0.64 / 0.58 and 0.85 of the instructions of the RTL islands; small cores such as cv32e40p stay in the islands. Thresholds: `NVC_SV_AUTO_MIN_GROUPS`, `NVC_SV_AUTO_MID_WIDE`, `NVC_SV_AUTO_MID_WIDE_PROCS`.
- SystemVerilog: `--sv-engine=fast` chunk functions call the mark exit with its arguments in registers, without the stores of the arguments to the argument array, of the unused result and of the TLAB dirty flag (C906 CoreMark -1.1% instructions).
- SystemVerilog: the `--sv-engine=fast` settle loop reads the dispatch entry of a cone once (C906 CoreMark -0.5% instructions).
- SystemVerilog: a `--sv-engine=fast` flip-flop cone whose sample changes none of the nets it writes reports so, and the runtime skips its commit call (72% of the commits on C906 CoreMark changed nothing; C906 CoreMark -2.4% cycles, -0.8% instructions). svsim ABI 19.
- SystemVerilog timing checks: a signal's first change at time zero, out of the x or z it starts with or out of the zero of a two-state variable (`bit`, or any variable with `--2state=all`), is no longer a timing-check event in any engine. A reset tied high and used as the reference of `$hold(posedge rst_n, ...)` reported a violation at time zero. Other changes at time zero and all later ones are checked as before; `--strict-timing-checks` (at run time, or `NVC_STRICT_TIMING_CHECKS=1`) restores the old behaviour. Limits are in TODO.md.

## nvc-sv 0.26.1 - 2026-12-12
- Testing: the differential fuzzer `test/fuzz` has a mixed-language tier M1 (VHDL and Verilog modules alternating over two or three levels, inout buses with several drivers, pulls and weak drivers on both sides) whose oracle is the same design written all in SystemVerilog, compared per time step; and a baseline mode (`--baseline <build>`) for every tier that reports any difference against a reference build.
- VHDL: the default binding of a component (IEEE 1076-2008 7.3.3) no longer depends on which other libraries are loaded. A component whose entity is in a library named in a library or use clause (such as `unisim.FDRE`) was bound to a Verilog module of the same name in another library, such as `unisims_ver.FDRE`, whenever that library was loaded by an extra top-level unit (`unisims_ver.glbl`). The entity of the work library, then of the libraries of the context clauses, then of any other loaded library in name order is used, and a Verilog module only if no entity is found.
- `nvc-sv --install quartus` with a Quartus 13.0 style `eda/sim_lib`: no longer stops at the missing `cyclonev_hssi_components.vhd`; installs `stratixgx` and `stratixgx_gxb` (the HSSI package belongs to its own library) and the `*_pcie_hip` libraries (cycloneiv, arriaii, arriaiigz, hardcopyiv, stratixiv, stratixv, arriavgz) for VHDL-93. Those libraries pass a bit string literal as the operand of `sll` to the overloaded `To_StdLogicVector`, which is ambiguous in VHDL-2008 (`BIT_VECTOR` or `STD_ULOGIC_VECTOR`, IEEE 1076-2008 12.5), so they are not installed for 2008.
- SystemVerilog: a function or task called by its simple name which the module does not declare is looked for first in the complete compilation unit (`$unit`, including subroutines declared or explicitly imported after the module, IEEE 1800-2017 23.8.1, 26.3) and then per instance in the enclosing scopes which instantiate it (IEEE 1800-2017 23.8, including multiple parents, nested levels and generate blocks); before, it was a "no visible declaration" error when the file was analysed. A name which neither the compilation unit nor any enclosing instance declares is now reported when the design is elaborated.
- SystemVerilog: an event trigger (`->e`, `->> e`, `->f[i]`) in an `always @*`, `always_comb` or `always_latch` block or in a function they call no longer stops with "sorry, V_EVENT_TRIGGER in an expression or procedure with an implicit sensitivity list is not supported": the event is not read, an index and a delay are (IEEE 1800-2017 9.2.2.2).
- SystemVerilog: inout port expressions (IEEE 1800-2017 23.2.2.1) including selects and concatenations (`module m(.P({a, b}), .Q(c[1:0]))`), modules whose ports alias the same internal net (`module aliasv(.PLUS(w), .MINUS(w)); inout w;`), and partial or concatenation net `alias` statements (`alias a[3:0] = b[7:4];`, `alias {a, b} = c;`, IEEE 1800-2017 10.11) are now supported through bit-level net merging, with IEEE 1800-2017 10.11 legality checks (matching net type and width, nets only, no self-alias).
- SystemVerilog: a concurrent assertion (`assert property`) inside an `always @*` or `always_comb` block, such as `if (count >= 15) P: assert property (...)`, no longer stops with "sorry, V_PROP_SPEC in an expression or procedure with an implicit sensitivity list is not supported": the assertion is still not checked in a procedure (a warning says so) and adds nothing to the sensitivity.
- Mixed language: a Verilog or VHDL leaf driving one bit of an `inout` vector port from another bit of the same port through a mixed-language parent no longer hits the delta-cycle limit; partial driver updates on effective-value vector nexuses now split and preserve unchanged sibling bits.
- Mixed language: `std_logic` / `std_logic_vector` ports connected to Verilog nets preserve weak strength (`'H'`/`'L'`/`'W'` <-> weak `1`/`0`/`x`) in both directions across `in`, `out`, and `inout` ports, and Verilog `x` maps to VHDL `'X'`/`'W'` instead of `'U'`.
- SystemVerilog / VPI: `%v` and `vpiStrengthVal` now preserve drive strength on constant bit-selects of vector ports (pure Verilog and mixed VHDL) and report strong drive (`St0`/`St1`/`StX`) rather than `Hi0`/`Hi1`/`HiX` on unpacked logic signals without strength bits (such as an initialized variable output port alone on its net, IEEE 1800-2017 21.2.1.5).
- SystemVerilog: enabled `bufif0` and `bufif1` gate primitives with `z` data now drive `x` per IEEE 1800-2017 Table 28-5.
- Mixed language: a Verilog module whose ports alias one another (a jumper `module jmp(.A(w), .B(w))`, a port expression or an alias) used inside a VHDL entity that a Verilog design instantiates, with the jumper's ports connected to inout ports of that entity, gave wrong values (one port stayed `z` while the other was driven, and a conflict was not `x`) in both engines. It is now stopped at the start of the run with "sorry, aliasing two ports together is not supported when the ports are connected to an inout port of a VHDL entity instantiated from Verilog", as before 0.26.0; the same module under a VHDL top level works.
- Mixed language: an inout port of a Verilog module connected to a bit-select or part-select of the same width as the port, such as `sub u(.p(d[3]))` in a pad ring, is no longer taken for a net alias: the VHDL to Verilog inout vector keeps the 0.26.0 converters and the instruction count of the simulation (it had doubled).
- SystemVerilog: a recursive generate more than 64 levels deep calling a subroutine of an enclosing instance no longer overflows a fixed array at elaboration. Binding upward subroutine names no longer takes quadratic time in the number of sibling instances (20000 instances: 53 s to 2 s), and a module calling only subroutines of the compilation unit shares its body between instances again.
## nvc-sv 0.26.0 - 2026-12-11
- VHDL: a record aggregate whose array element has a constrained record element constraint, such as `arg2(W-1 downto 0)` with `W = 0`, and a value of an unconstrained type like a function result no longer crashes at initialisation (`variable STD.STANDARD.BIT_VECTOR not found`); this came from the merged upstream fix for #1779.
- VHDL: `SetVhdlAssertEnable(ERROR, false)` (or any severity) silences the messages of the built-in `MATH_REAL.SQRT` and `NUMERIC_STD` division checks again, as it does the assertions of the package source; the merged upstream `SQRT` implementation reported its domain error regardless.
- VHDL: an entity instantiated without a generic map entry for a generic that has a default value folds its architecture with that default again, as before the merged VITAL checks (upstream 52a861e0). Fixes a function parameter whose subtype depends on such a generic not being converted to the subtype's bounds (`index 2 outside of NATURAL range 11 downto 3`), and restores the removal of null slice assignments and other constant folding in instances that use a default generic (olo, 1.9% fewer instructions).
- VHDL: `std.env.finish`, `std.env.stop` or any other subprogram implemented by a `foreign` attribute, called from a clocked process, is no longer fused into an RTL island as an empty procedure: the run now ends at the call with the default `--rtl-islands` as it does with `--rtl-islands=off`.
- Library format changed (svsim ABI 18 and the upstream merge): libraries analysed or installed with an earlier version, including the libraries `nvc-sv --install` put in `~/.nvc-sv/lib` (OSVVM, UVVM, VUnit, vendor libraries), must be analysed or installed again. Coverage databases written by 0.25.0 or earlier cannot be read or merged (database version 15).
- Upstream nvc changes up to 2026-12-07 are merged (listed under "Upstream nvc changes after 1.23.0" below): VITAL level 0 and level 1 compliance checks, and `--no-timing-checks` also sets the `TimingChecksOn` generic of VITAL models to false; `${VAR}` in `-f` command files; the VHPI `vhpiCompNameP` property and the `vhpiCbStartOfProcesses` callback; `'ACTIVE` is no longer true after a zero-delay assignment in a delta cycle with the same number at an earlier time; Cobertura reports count each branch outcome and give a branch line the hits of its branch; and several VHDL fixes (#1685, #1718, #1722, #1724, #1726, #1775, #1779, #1781, #1783). Upstream's rework of signal force and release, its removal of the instance name cache (#1764) and its direct lowering of VHDL assertions are not taken: nvc-sv keeps its own code for these.
- VHDL: an architecture instantiated more than once no longer crashes when a procedure declared in a process drives a signal of an enclosing block and a generate statement or an instance of an entity that uses `'INSTANCE_NAME` or `'PATH_NAME` is elaborated between the instances (#1764). The later instances reuse the code of the first one and now always get the same layout.
- SystemVerilog constraints: an expression known before solving, such as `-1` in `t == -1` or `t inside {[-3:-2]}`, is evaluated in the size and signedness of the comparison (IEEE 1800-2017 11.8.2), so a 64-bit unsigned `t` gets all ones instead of `64'h00000000ffffffff`; this also applies to `>`, `<`, `dist` values (`2**W-1` in the dist of a 64-bit unsigned variable is all ones again, as in a relational constraint with the same bound), implications and 128-bit variables. A signed parameter on its own is still zero-extended.
- SystemVerilog constraints: a member of an element of a parameter array of unpacked structures selected by a random index (`v == TAB[i].f`) is now looked up in the table; before, the solved values could violate the constraint without an error. Arrays of unpacked structures declared with bounds that do not start at 0 (`s_t a[1:4]`, `s_t t[3:0]`) are indexed from those bounds in constraints, in `foreach` and in element selects, like in procedural code.
- Mixed language: a Verilog module with `specify` path delays instantiated from VHDL now gets the warning that its paths are not applied, once for each module; before, they were ignored silently.
- VHDL: a `force in`, or a `force` with the default mode, through an external name on a port of mode `in` changes only the value of the port, not the signal connected to it (IEEE 1076-2008 10.5.2.1, 14.7.3.3). Before, the port shared its signal with the actual whenever it was associated with a signal name, so the force was also seen outside the instance, unless `--no-collapse` was used. Forces in the architectures of the design are found before the ports are elaborated; a force found only after the port it targets (in an instance bound by a configuration declaration, or inside an `if` or `case` generate statement after the target) gives a warning that suggests `--no-collapse`.
- SystemVerilog: a `foreach` constraint over a `rand` dynamic array or queue whose size the solver chooses, with a function call in its body such as `foreach (q[i]) q[i] < lim(i);`, now applies to every element. Before, it was unrolled over the size the array had before `randomize()`, so the first call constrained no elements and a call that grew the array left the new elements unconstrained.
- Speed: an `always` block sensitive to an edge of a constant bit-select, a one-bit part-select or a one-bit packed structure member (`@(posedge clkv[0])`, `@(negedge rst_s.n)`), also as an asynchronous reset, runs in the RTL islands and the fast SystemVerilog engine instead of in the kernel.
- Waveform runs (`--wave`) now reuse the saved elaboration instead of lowering the design again, and adding many signals to the waveform no longer rescans the design's lookup tables for each signal: waveform setup is faster on large netlists and SystemVerilog designs.
- VHDL waveforms: a null array of elements other than characters, such as `integer_vector(1 to 0)` or an array of vectors with a null range, no longer crashes a run with `--wave` (FST and VCD); it has no elements and is left out of the dump.
- SystemVerilog: a process waiting in an event control on an operand compared by value, such as a queue or dynamic array, no longer copies the operand each time it is checked, so its memory no longer grows with simulated time until a garbage collection. This made cocotb's Timer memory test fail on a Verilog design with `@(string_port)`.
- Speed: an event control on a string variable, port or class member (`@(s)`, `always @(name)`) waits for the string to be written instead of checking it in every delta cycle.
- VPI: an array of interface ports (`sv_if p[1:3]`) has its size, range (`vpiSize`, `vpiLeftRange`, `vpiRightRange`, `vpiRange`) and an IO declaration (`vpi_iterate(vpiIODecl, instance)`, IEEE 1800-2017 37.13, also for the other ports), and `vpi_handle_by_index(p, i)` or the name `p[i]` gives a reference object for the element at its declared index whose `vpiActual` is the interface instance connected to it by position (23.3.3.5). Before, the element was looked up by the index of the actual array, so ports with other bounds or connected to a slice reached the wrong instance or none. cocotb's `test_sv_interface_ref` passes in full.
- Speed: a VPI handle, such as the one `vpi_register_cb` returns, takes a free slot from a list instead of searching the handle table, so registering a `cbAfterDelay` callback with many handles held costs about 15% less (2,739 to 2,323 instructions per register and fire with 256 held handles).
- Speed: with an explicit `--access` list, VPI remembers for each signal that it may be read or written, instead of building its full name and matching it against the list on every `vpi_get_value` and `vpi_put_value`: a 32-bit `vpiIntVal` read costs 904 instructions instead of 2,331 (887 without `--access`). Hidden signals give the same errors as before.
- Speed: a run with a VHPI plug-in (`--load`, such as cocotb) no longer pays for the VHPI phase callbacks (start and end of processes, last known delta cycle, next time step, end of time step, start of next cycle) in every delta and time step while no callback for that phase is registered, and arming one again no longer allocates memory. A mostly waiting VHDL bench under `--load` is back to the cost of the HDL alone; with one repeating callback registered, it costs 4,336 instead of 6,520 instructions per clock cycle on a small design (0.25.0: 5,472).
- VHPI, mixed language: the nets and variables of a Verilog module instantiated as a component below a VHDL design are VHPI signals of type `std_ulogic` (scalars) or `std_ulogic_vector` with the range of the declaration (vectors and integer variables), listed after the ports. `vhpi_get_value`, `vhpi_put_value` (deposit, force and release) and value change callbacks go through the VPI model, so the Verilog rules apply: a released variable keeps its value, a released net takes the value of its drivers again; `L`, `H` are put as `0`, `1` and `U`, `W`, `-` as `x`. cocotb's `mixed_language` example passes both tests with a VHDL top level.
- VHPI, mixed language: inside a Verilog module instantiated as a component, real, shortreal and realtime variables are signals of type `real`, string variables of a subtype `string(1 to N)` that follows the length of the string, packed structures and unions, enumerations and packed arrays are `std_ulogic_vector`, and unpacked arrays are arrays with the declared range whose elements are any of these. The elements of vectors and arrays have handles (`vhpiIndexedNames`, `vhpi_handle_by_index`, and `vhpi_handle_by_name` with an index such as `mem(2)`, which also works for VHDL objects). Verilog instances inside the module are instances with their own ports, nets and variables, at any depth, and generate scopes are for generate iterations named `g(0)` (or if generates for named blocks). With a VHDL entity instantiated by such a module and a Verilog module below that entity again, every level is reached by descending and by full name; cocotb descends through all of them. Unpacked structures and unions, events, class and chandle variables give a "sorry" naming the kind of object; the value of a whole array of vectors is read and put through its elements.
- VHPI, mixed language: the ports and generics of a Verilog module instantiated as a component below a VHDL design are those of the component, with its VHDL types such as `std_logic` and `std_logic_vector`. A value put with `vhpi_put_value` (deposit or force) on an input port reaches the Verilog module, reads and value change callbacks see the values of the VHDL design. Before, the ports had the internal types of the Verilog nets (`T_LOGIC`, `T_WIRE` with strength bits), so a value in the usual VHDL formats was rejected and an integer was taken as a raw net value (cocotb's `mixed_language` example). Looking up a Verilog name that VHPI cannot show (such as a Verilog instance inside the module) gives a "sorry" error that says so instead of "not found".

## nvc-sv 0.25.0 - 2026-12-11
- SystemVerilog timing checks: `$setuphold` and `$recrem` with a negative limit (IEEE 1800-2017 31.9) now run on the delayed reference and data signals, with the limits adjusted so the window is the same: a violation is reported, the `timestamp_condition` and `timecheck_condition` are read and the notifier toggles at the time of the delayed events, not of the undelayed ones, so a flop on the delayed clock and data ends with `x` after the violation instead of having the clean delayed clock edge overwrite it. A delayed signal named in one check is used by every check on that signal, and a negative limit whose reference or data signal has none gets an implicit one (1800-2017 31.9.1 examples 1 to 3; one-bit signals and bit selects: for a vector the warning that the limits cannot be met remains). The violation window of a negative limit is exclusive of its end points (31.9.1): a data change exactly at the start of a window after the clock edge is no longer a violation.
- Speed: SDF interconnect, port and module path delays of gate-level netlists run inside the fast SystemVerilog engine when the cells around them do, with one shared delayed-update queue, instead of in the kernel. The combinational cells between flip-flops whose delays come from SDF also run in the fast engine, each step replayed in delay order.
- Speed: timing checks (`$setup`, `$hold`, `$setuphold`, `$recovery`, `$removal`, `$recrem`, `$width`, `$period`, `$skew`) run in a table-driven stage of the kernel instead of one process per check, and wake only on the edges they test. A run with timing checks takes about 1.16 times as long as with `--no-timing-checks`.
- Speed: gate-level netlists without SDF run faster in the fast SystemVerilog engine: net declaration assignments such as `wire x = a & b;` run inside the engine instead of as kernel processes, and clocks derived through buffers and inverters inside cells are merged with their source clock. With `--sv-engine=islands` such netlists no longer run slower than the kernel.
- SystemVerilog: an input of a sequential user-defined primitive that changes from `z` to `x` is no change (a `z` input is read as `x`, IEEE 1800-2017 29.6), so the table is not evaluated and the output keeps its value; before, both the kernel and the fast engine could drive `x`.
- Speed: VHDL designs in RTL islands skip the feedback checks and output flushes of signals that no process of the island wrote in the cycle, and commit flip-flops per kind of storage.
- Speed: more VHDL processes run inside RTL islands: processes that only assign constants once at time zero, and flip-flop processes written with `wait until` on a clock edge as their first statement.
- Speed: small VHDL child instances, such as register and multiplexer entities, are placed into the RTL island of their parent, and an island output with a single unresolved driver is published to the kernel directly. Designs built from many small entities run up to 20% faster, the NEORV32 processor about 10%.
- Speed: SystemVerilog RTL designs run faster: CoreMark on the XuanTie C906 takes 26.1 s instead of 31.9 s, the C906 hello test 1.35 s instead of 1.50 s and the C910 hello test 3.5 s instead of 3.8 s.
- SystemVerilog: at time zero an `always_comb` or `always_latch` block runs after the `initial` and `always` procedures have started (IEEE 1800-2017 9.2.2.2), so the change of its outputs from x is an event for the processes that wait for them, in every engine; before, a waiter declared after the block missed it.
- SystemVerilog timing checks: `$setuphold` and `$recrem` now check their limits (IEEE 1800-2017 31.4, 31.9: one window around the reference event, negative limits allowed, notifier toggled), and `$width`, `$period` and `$skew` are implemented (31.4.1, 31.4.4, 31.4.5: thresholds, `&&&` conditions, notifiers, `edge` events), in every engine; `--no-timing-checks` skips them all. A reference event of `$width` or `$period` that is not an edge is an error. `$timeskew`, `$fullskew` and `$nochange` are still not modelled and give one warning each. A select of a terminal (`d[3]`) now names just that bit for every check, not the whole vector. SDF `SETUPHOLD`, `RECREM`, `WIDTH`, `PERIOD` and `SKEW` entries annotate these checks (IEEE 1800-2017 Table 32-2); `BIDIRECTSKEW` and `NOCHANGE` still warn. The `timestamp_condition` and `timecheck_condition` of `$setuphold` and `$recrem` (31.9.2) are applied: a timestamp is only stored while the first event's condition holds and a check is only made when the second event's condition holds.
- SDF back-annotation of gate-level and post-route netlists (IEEE 1497, IEEE 1800-2017 clause 32; guide in `GATE-LEVEL.md`): `--sdf=[SCOPE=]FILE` (repeatable) or a `$sdf_annotate` call in an `initial` block (constant file name, scope relative to the calling module, and the optional `config_file` (not supported), `log_file`, `mtm_spec`, `scale_factors` and `scale_type` of IEEE 1800-2017 32.9 in that order, empty arguments being the default) reads an SDF file at elaboration and applies it in every engine, also with the RTL islands and the fast engine; the values are saved with the elaborated design, so a separate run needs no option, and `--no-sdf` ignores `$sdf_annotate`. Entries are matched to instances by explicit paths (generate blocks, instance arrays, escaped identifiers), `INSTANCE *` and `CELLTYPE`, honouring `TIMESCALE`, `DIVIDER` and the `--delay` choice of `min:typ:max`. With `(DIVIDER /)` a `.` is an ordinary character of a name, so names such as `mem.0.0_RAM` written by place and route tools are read. The scope of `--sdf=SCOPE=FILE` is the instance the top cell of the file stands for, written from the top level (with or without the library) or relative to the top-level instance (`--sdf=dut=file` for `tb.dut`).
- SDF back-annotation applies `IOPATH` (with `COND`, `CONDELSE`, edges and bit selects), `DEVICE`, `PATHPULSE`/`PATHPULSEPERCENT` and `INCREMENT`/`ABSOLUTE` entries as the module path delays of each instance; `INTERCONNECT`, `PORT` and `NETDELAY` entries as inertial delays (reject = delay) of the input ports of the loads, also where the destination is a pin of a leaf inside wrapper modules, reached through part selects or concatenations; and `SETUP`, `HOLD`, `SETUPHOLD`, `RECOVERY`, `REMOVAL`, `RECREM`, `WIDTH`, `PERIOD` and `SKEW` entries as the limits of the timing checks, with port conditions and edges compared with the `&&&` condition and the edge of the event (IEEE 1800-2017 32.4.2) and `SCOND`/`CCOND` with the `timestamp_condition`/`timecheck_condition` of `$setuphold`/`$recrem`, including negative `$setuphold`/`$recrem` limits with their delayed signals (a check whose limit is zero in the netlist runs when SDF gives it a limit). `NOCHANGE`, `BIDIRECTSKEW`, `RETAIN` and per-delay pulse limits are ignored with a message.
- SDF diagnostics: an entry that matches nothing is a warning, the first ten of each kind on the console and all of them in `--sdf-log=FILE`, and a record that matched but could not be applied is counted apart; the end of elaboration prints `SDF: annotated N of M records, ...`. `--sdf-strict` makes these, a scope that is not in the design (one error naming it) and a file of which no entry could be annotated into errors. An SDF file that lacks only its last closing parentheses is read with one warning, and a reference to a module of the library that is not part of the design (such as `glbl`) gets a hint to add it as a top-level unit. `--dump-sdf-records` and `--sdf-records` are debugging aids. A 100k-cell, 50 MB file is read in under 2 seconds.
- SystemVerilog: module path delays of `specify` blocks are applied (IEEE 1800-2017 30.4 to 30.7): simple, edge sensitive and state dependent paths with `ifnone`, delay lists of 1, 2, 3, 6 or 12 values with the rules for transitions to and from z and x, `min:typ:max` values and `specparam`s (new option `--delay=min|typ|max`, default `typ`), the delay of the source that changed last, the larger of a path delay and a distributed delay, and inertial pulse rejection with the `PATHPULSE$` reject limits. The delays of an instance are kept with its output port connection, not in the body shared by instances. A path to an inout port, or in a module instantiated from VHDL, is ignored with a warning, and an output port with paths may be connected to a net or a concatenation of nets and bits or parts of them, the delay applying to the bits of the port before they reach each element, while a connection to a variable or a member held in memory is reported as not supported (use `--no-specify`). Modules whose paths all have zero delay are connected as if they had none. The combinational logic that can produce zero-delay glitches seen by a path runs in the kernel rather than in the RTL islands or the fast engine, so that every engine gives the same delays; a cell library whose cells have real path delays therefore simulates slower than with `--no-specify`. Designs without `specify` paths are not affected.
- Speed: module path delays of `specify` blocks run in a table-driven stage of the kernel instead of one compiled process per output, and only the combinational logic that can produce zero-delay glitches seen by a path stays in the kernel; flip-flops and the rest of a netlist with path delays now run in the RTL islands and the fast engine. A generate block inside a module with path delays no longer runs in the fast engine by mistake.
- Gate-level and post-synthesis netlists without SDF simulate about five times faster with the default engine (a routed ice40 PicoRV32 netlist runs 100k cycles in 14.0 s instead of 74.3 s, a routed ice40 NEORV32 netlist 40k cycles in 3.5 s instead of 17.3 s): variables that are never written are read as constants, and constant delays, `assign`/`deassign` holds, user-defined primitives, gate primitives, carry chains, non-blocking assignments with a constant delay and initial blocks that only set constants now run in the fast engine; instances that differ only in data parameters share one compiled body; `--sv-engine=auto` recognises subtrees of many small cells. RTL designs gain a little too.
- Verilog cell libraries: a `specparam` declared inside a `specify` block, path data sources without an edge, `realtime` mixed with `real`, `deassign`/`release` in `always @*`, a net read in its own declaration assignment and `const` variables in old-style functions are accepted; the initial value of a sequential UDP is an event at time zero; sequential UDP edges are the changes since the UDP last ran (a toggle flop with feedback no longer hits the delta limit); timing checks with a zero limit are not elaborated unless SDF gives them a limit; cells built from other small cells and UDP-based cells now run in the fast engine.
- Gate-level netlists: sequential UDPs (the flip-flops and latches of cell libraries) without delays, single-driver `tri0`/`tri1` nets, an `initial` block with a constant `if` on a parameter, and non-blocking assignments in a combinational `always` now run in the fast SystemVerilog engine instead of the kernel.
- Gate-level netlists built from flat cells of medium size (cells described with several `always` blocks and no sub-instances, such as arithmetic blocks) now run in the fast SystemVerilog engine with the default `--sv-engine=auto`. Branches of `if` and `case` statements in `always` blocks whose condition is a constant are removed at elaboration, and combinational processes that write a net read by level-sensitive logic can run in the fast engine.
- Memory: instances of small leaf cells in gate-level netlists are described by a table instead of compiled code per instance, which lowers peak memory and elaboration time of large netlists. Elaboration of any large design keeps less memory (a block of the runtime model was never released), and repeated failing library lookups are cached. Designs elaborated by an earlier version are elaborated again. Cells with SDF delays and timing checks are described by the table too: a flat netlist of 100,000 annotated cells elaborates in about 0.6 GB.
- Fixed a `force` or `release` by hierarchical name of a net inside an instance which is read by a single process: with the fast SystemVerilog engine the logic behind that net kept its old value.
- Fixed two use-after-free errors when the internal type table grows while a type is being built, and memory freed in the background is now released at once when nvc runs single-threaded.
- The compiled library format changed: libraries built by an earlier version must be compiled again.
- SystemVerilog: new elaboration options `--no-specify` (ignore `specify` blocks: path delays, the timing effect of `specparam` and all timing checks) and `--no-timing-checks` (keep path delays, skip `$setup`, `$hold`, `$recovery`, `$removal` and the other system timing checks and their notifier updates). The default is unchanged: checks are evaluated and violations reported as IEEE 1800 31 requires. Intended for gate-level and post-synthesis netlists. Both options apply to `specify` blocks; `--no-specify` also drops the module path delays, which are now applied (see the item on module path delays).
- Waveform dump: an array dumped with `--dump-arrays` writes only the elements which changed. A write to one element of a 64K-element VHDL array no longer writes or compares all of them (from 15 s to 0.1 s on such a design), and arrays of enumerations no longer repeat unchanged elements.
- Waveform dump: VHDL arrays of composite types and SystemVerilog memories (unpacked arrays of vectors, nets included, of any number of dimensions), unpacked structures and unions, and arrays of structures are now dumped by default with `--wave` within the budget of `--dump-arrays-bits=N` (default 1M bits per array and 16M bits in total; `0` for no limit) in the kernel, the RTL islands and the fast engine. Each dimension of a SystemVerilog memory is an FST scope of SystemVerilog array type, and unpacked structures/unions use FST struct/union scopes, so Surfer offers its memory view. Arrays over the budget are listed in one note; `--dump-arrays` without a count removes the size limits, `--dump-arrays=N` caps the first dimension at `N` elements, and `--dump-arrays=0` disables array dumping. An `--include` glob without wildcards that names an array exactly dumps it whatever its size, even with `--dump-arrays=0`. With `--access=auto`, only the memories that will be dumped are kept visible.
- SystemVerilog: the words of configuration declarations (`config`, `endconfig`, `design`, `cell`, `instance`, `liblist`, `use`, `library`, `incdir`, `include`) are reserved keywords from IEEE 1364-2001 (1800-2017 Annex B): using one as a module, port, net or variable name is now an error, as it is in the other simulators. They are ordinary names in `1364-1995` and `1364-2001-noconfig` (`--keywords=` or `` `begin_keywords ``), and as escaped identifiers.
- SystemVerilog: the delayed reference and data signals named by `$setuphold` and `$recrem` (IEEE 1800-2017 31.9) are driven: they are copies of the signals of the check, delayed by the least amounts which make every limit non-negative when a limit is negative (for a `--delay` choice of min:typ:max limits too), and plain copies with `--no-specify` or `--no-timing-checks`. A bit select of a delayed signal (`d_dly[1]`) is accepted. Before, a cell that clocked on a delayed signal never changed. Limits that depend on a module parameter are not examined for negative values. A delayed signal passes pulses shorter than its delay, in the kernel only (the RTL islands and the fast engine leave it to the kernel).
- SystemVerilog: `--delay=min|typ|max` chooses the component of every `min:typ:max` expression (IEEE 1800-2017 11.11), not only of module path delays: delays of gates, nets, continuous assignments and procedural statements, parameters and local parameters, and values in expressions. The choice is kept in the elaborated design.
- SystemVerilog: the condition of a state dependent module path may read nets and variables of the module as well as its input ports (IEEE 1800-2017 30.4.4.1), also with the RTL islands and the fast engine. Before, such a path was ignored with a warning. A condition that reads a memory or a hierarchical name is still ignored with a warning.
- SystemVerilog: a module may have the same name as a port, net or variable of the module it is instantiated in (module names are in their own name space, IEEE 1800-2017 3.13), as in netlists whose IO wrapper modules are named like the top level ports.
- SystemVerilog: the drive strength of a gate primitive, such as `buf (pull1, pull0) g (w, x);`, is applied; before it was ignored and the gate drove with strong strength, which resolved against a strong driver of the same net to x.
- Constrained random: `rand` arrays of unpacked structures (including multi-dimensional arrays and structures with `rand` array members), `rand` associative arrays of arrays and of structures, and nested `rand` associative arrays of class handles are supported in `randomize()` and `foreach` constraints (IEEE 1800-2017 18.4, 18.5.8.1). `randomize()` resizes `rand` dynamic arrays and queues of class handles (keeping existing handles and filling new entries with `null`), outer dynamic arrays and queues of dynamic arrays or queues, and dynamic arrays and queues of structures with array members. Multi-dimensional and partial `foreach` over fixed-size arrays of class handles, array reductions with `with` clauses over arrays of structures and `rand` associative arrays, and `.size()` of locator methods (including `unique()` and `unique_index()`) work in constraints.
- SystemVerilog: `$sampled` gives the Preponed value in procedural code (`always`, `initial`, `always_comb`, `always_latch`, `always @*`) and continuous assignments without making implicit sensitivity lists depend on the sampled copies (IEEE 1800-2017 16.5.1, 16.9.3). `$past` with tick count and gating expression works in `always` procedures (starting from the default sampled value before the first tick), sampled value functions may use a clocking event different from that of the enclosing assertion or procedure (including global clocking functions), and future global clocking functions handle sequence and property formal arguments.
- SystemVerilog: `force` and `release` (and `assign`/`deassign`) work on unpacked structures, their members (including bit- and part-selects of members wider than 64 bits) and elements of arrays of structures, on singular dynamic types (`string`, class handles, `event`, `chandle`, virtual interfaces, `mailbox`, `semaphore`, `process`), and on unpacked arrays or slices with an array assignment pattern (IEEE 1800-2017 10.6.2, 10.9.1). Releasing a packed signal now changes only the bits that are forced.
- VPI: an edge of a SystemVerilog object changed by `vpi_put_value` (no delay, force or release) is seen at the put rather than deferred to the end of the region, so back-to-back updates in one callback trigger each edge consistently across the kernel, RTL islands and the fast engine (IEEE 1800-2017 38.34). Delayed puts honour inertial and transport cancellation when they mature, while zero-delay puts remain events of the current time step.
- SystemVerilog: `instance` clauses of a `config` declaration apply to instances inside `generate` blocks (IEEE 1800-2017 33.4.1.6), including during RTL island and `--2state=islands` analysis.
- SystemVerilog: `%p` now prints elements of unpacked arrays with negative index bounds (such as `[-1:0]`) properly instead of showing `x` for negative indices (IEEE 1800-2017 21.2.1.7).

## nvc-sv 0.24.1 - 2026-12-05
- SystemVerilog: a failed `randomize()` or `std::randomize()` now says why without `NVC_CRV_DEBUG`. The message names the call, the class of the object and the constraints that cannot hold together, each with its source file, line and text (inline `with {}` constraints included; the first five are listed, and a call that fails repeatedly lists them only the first three times). It is a warning when the result is ignored, a note when the caller checks it or discards it with `void'()`; the variables keep their values (IEEE 1800 18.11). `NVC_CRV_DEBUG` still prints the solver detail.
- Two-state runs (`--2state`, `--2state=all`, `--2state=islands`, `NVC_2STATE`) now run a plain `always @(...)` or `always @*` block that waits only on level events and has no other timing control once at time zero in every engine. In four-state such a block runs when its inputs change from x; with two-state they start at 0 and a block whose inputs never change (for example a decoder of flip-flops a reset keeps at 0) never ran. Mixed lists such as `@(posedge clk or a)` and blocks with delays or waits inside are not affected, and four-state simulation is unchanged. `--no-2state-time0` (or `NVC_2STATE_TIME0=0`) restores the old behaviour; `--2state-time0` is still accepted but an error without `--2state`.
- Two-state runs give the same results in every engine: fixed the time-zero events of variables driven by continuous assignments, ports and flip-flops, `--2state=islands` with configurations, with generate blocks and with `--rtl-islands=off`, and selects of two-state concatenations, which are now two-state.
- The delta cycle in which `$finish` is called is completed in the kernel, the RTL islands and the fast SystemVerilog engine alike; combinational processes woken in that step stay pending.
- SystemVerilog: the `%v` (net strength) format is implemented, and `%t` formats values wider than 64 bits.
- SystemVerilog: a hierarchical reference in an event control watches the net it names.
- Waveform dump: ports connected to genvar-indexed or `+:` selects, more Verilog types and the members of interface ports are dumped.
- Waveform dump: one note is printed when unpacked structures or unions are left out of the dump (they are kept in memory).
- Waveform dump: one note lists the SystemVerilog unpacked arrays (memories) that are not dumped. With `--access=auto`, `--wave` no longer keeps these memories visible just for the dump.
- Dumping a very large VHDL array with `--dump-arrays` no longer builds per-element temporaries on the stack (stack overflow at about a million elements with a small stack limit).
- `examine` in the Tcl shell no longer crashes on Verilog signals, and a model is not reset twice when `-i` and `--do` are chained.
- `NVC_JIT_CACHE_DRAIN=<seconds>` (default off): at exit, wait up to that long for the background JIT threads to finish the functions still queued, so they are stored in the JIT cache. Without it the queued compiles are dropped when the run ends and a design with many hot functions (for example a large SystemVerilog CPU) warms its cache over several runs. Use it to prime a persistent cache or for benchmarking; it makes the exit of a cold run take as long as the remaining compiles.
- The build detects git checkouts where `.git` is a file.
- nvc-sv IDE: `access` and `access_file` in the `[nvc]` section of `nvc-sv.toml` choose which signals the simulator keeps observable (`--access`).

## nvc-sv 0.24.0 - 2026-12-03
- No simulator changes; the version follows the toolchain. This release adds lint rules to nvc-sv IDE and `nvc-sv-project lint`.

## nvc-sv 0.23.1 - 2026-12-03
- Cobertura export (`--cover-export --format=cobertura`) counts only statement and branch items: toggle, expression, FSM state, functional and assertion items no longer create line entries or change the `line-rate`.

## nvc-sv 0.23.0 - 2026-12-03
- Assertion coverage (`--cover=assertion`, included in `all`) across VHDL `assert`, PSL `assert`/`assume`, and SystemVerilog concurrent (`assert`/`assume`/`expect`) and immediate (`assert`/`assume`, including deferred `#0`/`final`) directives, tracking attempts, passes, vacuous passes, failures, and disabled counts across the kernel, RTL islands, and the fast SystemVerilog engine; SystemVerilog `cover property`/`cover sequence`/immediate `cover` directives are recorded under `--cover=functional` alongside PSL `cover`.
- Coverage reporting and export: added an `Assertions` tab and summary column to HTML reports, support for assertion coverage in `--cover-merge` and exclude files, and JSON export via `--cover-export --format=json`.
- Speed: SystemVerilog `report` and immediate assertion blocks and concurrent assertions (also those in generate blocks) run inside the RTL islands and the fast SystemVerilog engine, and single-clock VHDL PSL directives are fused into the flip-flop domains of VHDL RTL islands; `--cover=assertion,functional` keeps these engines active.
- Helper processes and signals created for assertions are no longer shown in waveform dumps or VPI iterations; `$sampled` values stay readable through VPI.
- Coverage database format bumped to version 14 (regenerate `.ncdb` files created with earlier versions); compiled VHDL/SystemVerilog library format is unchanged from `0.22.x`.

## nvc-sv 0.22.2 - 2026-12-02
- Compiled libraries are written deterministically, so rebuilding nvc-sv no longer causes spurious checksum mismatches with libraries compiled before. The library format is unchanged, but external libraries compiled with an earlier version may need to be installed again once.
- `--install libero` installs the Microchip Libero simulation libraries of every family for each configured VHDL standard, from the `vtl/95` folder of the known install layouts (`ACTEL_SW_DIR` is used when `LIBERO` is not set).
- The VUnit installer removes stale `vunit_lib` work libraries before compiling each standard, and install paths that contain spaces work.
- SystemVerilog: a constant function that calls functions declared later or calls itself through another function is folded in constant expressions, and is not folded too early when it refers to parameters that are not yet bound.
- SystemVerilog: compiler directives such as `` `timescale `` between leading `(* ... *)` attributes and a design unit are accepted.
- PSL: `default clock is rose(...)` and `fell(...)` are parsed in VHDL.

## nvc-sv 0.22.1 - 2026-12-02
- Run option `--status-file=PATH` writes periodic JSON snapshots of simulation time and wall time from a background thread while running, without adding work on the simulation thread.
- Fixed infinite recursion in `wave_value` when inspecting signals before steady state (e.g. pausing at time 0 with a live waveform viewer attached).
- SystemVerilog: allow implicit `this` for `srandom`, `get_randstate` and `set_randstate`; infer input direction for non-drivable actuals on Verilog black-box ports; count SystemVerilog interface ports in `--scan` output.

## nvc-sv 0.22.0 - 2026-12-01
- `--sv-engine=auto` is the default: for each part of a SystemVerilog design the elaboration chooses the fast engine (large synthesizable subtrees) or the RTL islands and keeps the choice for the run. `--sv-engine=fast` and `--sv-engine=islands` (or `NVC_SV_ENGINE`) force one of them. Waveforms, VPI/VHPI plug-ins, DPI, `force`/`release` and the debugger work with both.
- `--access=auto` is the default: signals that no process, VPI/DPI call, waveform or debugger request needs are not kept as separate signals. `--access=full` (or `NVC_ACCESS=full`) keeps every signal observable; `--load`, `--debug-stmts` and Tcl imply it. Run-time hierarchical paths (`uvm_hdl_*`) work; an optimised-away signal gives an error that names `--access=full`.
- SystemVerilog `force` and `release` take effect immediately (IEEE 1800 10.6.2) in the kernel, in islands and in the fast engine.
- Speed: parallel lowering at elaboration stored with the elaborated design, JIT cache keys computed without generating code, JIT compile threads independent of `NVC_THREADS` (`NVC_JIT_WORKERS`), compact packed memories with huge pages, direct calls of compiled chunks in the fast engine, faster FST dumping (compression on a writer thread, direct reads of island signals).
- `--2state` is honoured by the fast engine; `--2state=all` division, modulo and power by zero give 0 in the kernel too.
- SystemVerilog fixes: `inside` wildcard equality for all integral items, wide vector equality, shifts by 64 or more, whole-array hierarchical references and initialisers, inout ports of hierarchical selects, output arguments of function calls, flip-flops and same-delta blocking writes, forward references with `--relaxed`, very large signals; BlackParrot and VeeR-EH2 run and NVDLA no longer crashes.
- `--stats` and `NVC_SVSIM_STATS` report engine statistics, including the number of units rebuilt at run time.

## nvc-sv 0.21.0 - 2026-11-29
- Library format changed: reinstall libraries compiled with an earlier version (OSVVM, VUnit, UVVM, vendor libraries).  Libraries analysed by 0.20.x now give the usual "should be reanalysed" error instead of crashing during elaboration.
- Speed: speculative two-state RTL islands are on by default.  An island whose values are all `'0'`/`'1'` runs a packed two-state variant and returns to the four-state code as soon as another value appears; results are unchanged.  `--no-island-spec` (when elaborating or running) or `NVC_ISLAND_SPEC=0` turns them off.
- Speed: copies of one clock share one leader that writes them all; island objects live in a huge-page arena; SystemVerilog island clusters keep a dirty bitmap and each clocked super-domain samples and commits through a flat program; cheaper run guards for VHDL processes that may print IEEE warnings; unchanged values on wires between two-state and four-state islands are skipped.
- Speed: the JIT remembers hot functions between runs and loads them from the cache on their first call, loops in interpreted code count towards compilation, and cache keys use the CPU's SHA instructions: warm start-up of large designs is clearly faster.
- Memory: the kernel copies of island memories that nothing outside the island reads are given back after reset (Linux), which lowers peak memory of large SystemVerilog cores by 25-35%. `NVC_ISLAND_MEM_RELEASE=0` keeps them.
- Reports are printed in a stable order within a delta cycle by default (`--report-order=immediate` restores the old order).
- SystemVerilog islands now follow the scheduling semantics of IEEE 1800 per time step: values at the end of each time step, report text and time, and the processes that run are the same as with `--rtl-islands=off`, but the delta-cycle numbers printed in SystemVerilog reports and the order of lines within one time step where the standard leaves it open may differ, and zero-width glitches may not be seen. VHDL keeps exact delta-cycle semantics. `--rtl-islands=off` remains the reference mode.
- SystemVerilog fixes: signedness of `?:` from its context; `x && {...}` is `x`; unary minus of a value with unknown bits is all `x`; reduction and `!` results widen to the context of a shift; `?:` with a packed-struct operand; second memory index in an implicit sensitivity list; partly out-of-range indexed part-select writes; a 2-state variable gets a time-0 event only when its value is not 0 (IEEE 1800 4.3, 9.4.2); unsized literals inside a packed concatenation are an error (11.4.12); hierarchical reads of island memories from other processes; fused `always @*`/`always @(...)` blocks wait for their first event.
- SystemVerilog additions: `extern module`, port expressions in non-ANSI headers, `cmos`/`rcmos` switches, UDP instance delays, remaining `specify` items, `$readmemh`/`$readmemb` into associative arrays, data types in `$bits` and array queries, selects of function call results, `let` in the compilation unit, user-defined nettypes on ports, virtual interfaces compared with interface instances, `process::status()` names, strings from values wider than 64 bits, and clean "not supported" diagnostics for real operands in constraints and `wreal` nets.
- Testing: `test/fuzz` (hdlfuzz) is a differential fuzzer for VHDL and SystemVerilog designs that compares island modes with `--rtl-islands=off` and, optionally, GHDL, Icarus and Verilator; late-observer VPI/VHPI probes check that values read, forced or watched mid-run match the reference.

## nvc-sv 0.20.1 - 2026-11-26
- Speed: per-thread lockless bump slabs (`mspace`) for small heap allocations (< 512 B), with safe multi-threaded GC pinning and a free-list hint cursor.
- Speed: `wait until` statements keep their sensitivity triggers armed across non-matching wakeups instead of clearing and re-arming on every edge.

## nvc-sv 0.20.0 - 2026-11-26
- Library format changed: reinstall libraries compiled with an earlier version (OSVVM, VUnit, UVVM, vendor libraries).
- Compiled RTL islands are on by default (`--rtl-islands=hier`) for both VHDL and SystemVerilog, fusing combinational DAGs and clocked processes into compiled state functions with hierarchical super-islands, shared clock domains, direct island-to-island wires and full VPI/VHPI/waveform/`force`/`release` interoperability. `--rtl-islands=off` falls back to per-process scheduling.
- Opt-in acceleration modes: `--2state=off|islands|all` (`NVC_2STATE`) for two-state SystemVerilog simulation, and `--threads=N|auto` (`NVC_THREADS`) for multi-threaded island and read-only SVA evaluation.
- Speed: persistent relocatable AOT LLVM object cache (`--jit-cache`, `--jit-cache-dir`) with parallel cold LLVM compilation, SWAR/SSE4.1/AVX2 fast paths for IEEE `std_logic_1164`/`numeric_std` intrinsics, O(1) event-driven end-of-cycle polling, TLAB allocation for wide vector temporaries and adaptive soft-GC pacing.
- SystemVerilog and VHDL fixes: deferred type-parameter resolution and `$bits` folding, `fork..join_none` heap capture across nested forks, implicit sensitivity list fixes, fatal diagnostic for external names traversing unbound components, and preserved `'last_value` across same-delta deposits.

## nvc-sv 0.19.0 - 2026-11-24
- Library format changed: reinstall libraries compiled with an earlier version (OSVVM, VUnit, UVVM, vendor libraries).
- Constrained random: new solver with exact uniform sampling (rejection sampler, BDD and SAT stages in front of a finite-domain search), per-component decomposition, incremental sums, `unique` propagation and soft-constraint relaxation; per-value `dist` weights, `dist` under `if`/`foreach` and over solver-sized arrays, `<->`, `disable soft` under conditions, `std::randomize` on arrays, associative arrays and members, `rand`/`randc` struct members, static `constraint_mode`/`rand_mode`, array reductions, values wider than 64 bits, staged solving for functions with random arguments, more than 64 constraint blocks. Each process has its own random stream (18.13-18.15); values for a given seed differ from 0.18.0. `--check-crv` lowers all constraint code at elaboration; `NVC_CRV_STATS=1` prints solver statistics.
- Speed: watched polled waits on associative arrays (also string keys), cheaper process dispatch and level-only wakeups, word loops for 4-state packing and wide operations, direct `$readmemh`/`$readmemb`, fast code generation for huge functions; `for`-generate bodies are lowered once and shared across instances.
- Verilog coverage: toggle coverage with per-body tags and `coverage off`/`on` pragmas, specification and exclude files, merging, HTML reports with Verilog names.
- Mixed language: VHDL external names through Verilog scopes and generate blocks, to SystemVerilog signals (with `'event`) and Verilog parameters; `bind` to VHDL entities; VHDL configurations binding Verilog modules; `real` ports; open VHDL inputs with a null range; `force`/`release` of integer VHDL signals.
- SystemVerilog: net aliases, `std::` built-in types, inherited nested classes, class and method specifiers (`:final`, `:initial`, `:extends`), extern methods with implicit return types, forward enum/struct/union typedefs, clocking block references, unsigned 64-bit `/` and `%`, initialisation events for continuously assigned variables, and many more IEEE 1800 checks (invalid named parameter overrides are now an error, pure virtual methods, static calls, `const` properties, casts, non-blocking assignments, DPI-C names and exports, package exports, covergroup bins, method call arguments).
- VHDL: VHDL-2019 nested packages; generic-mapped package headers; PSL declarations in the concurrent statement part; `OPEN` inputs in primary bindings; TEXTIO `READ` of `real` checks overflow and accepts values without a decimal point; exact `MATH_REAL."**"` for integer exponents; PSL `next_e` and mixed `std_logic`/`boolean` operands fixed; no cascading errors after a missing design unit.

## nvc-sv 0.18.0 - 2026-11-21
- SystemVerilog: bit-stream casts to dynamic arrays and queues (with padded unpacking), and streaming (`{<<{...}}`, `{>>{...}}`) of unpacked structures.
- SystemVerilog: `==` and `!=` on associative arrays.
- SystemVerilog: the bound of a bounded queue (`[$:N]`) is enforced on assignment and push.
- SystemVerilog: `const'(expr)` casts, and method calls and member selects chained on a static cast.
- SystemVerilog: non-constant step arguments of the enumeration methods `next()` and `prev()`; enumeration `first`, `last` and `num` and pure string methods in constant expressions.
- SystemVerilog: run-time dimensions, typedefs and slices in the array query functions (`$size`, `$high`, `$low`, `$left`, `$right`, `$dimensions`, `$bits`).
- SystemVerilog: `force` and `release` of concatenations.
- SystemVerilog: the default value of an input port applies to a blank positional connection; the arguments of `new` are passed to the base class when a derived class defines no constructor; members can be written through `const` class handles and virtual interface handles; `%t` formats time with any precision.
- SystemVerilog: more IEEE 1800 checks reject invalid code, among them casts, assignment targets, virtual method overrides, constructor arguments, enumeration overflow, assignment pattern keys and counts, writes and `output`/`inout` connections to `const` variables, a `$` index on a dynamic array and edge controls on named events.
- VHDL-2019: range record expressions in ranges, variable ports of composite types with protected subelements, discrete object attributes, and mode views of array elements in drivers and port maps.
- VHDL: predefined attributes as actuals of generic functions, disconnection specifications of array elements, slices and record elements, and open array constraints on access subtypes that designate arrays.
- VHDL: the labels of loops and sequential blocks are part of `'PATH_NAME` and `'INSTANCE_NAME`, and block configurations of default-bound component instances are resolved.
- VHDL: file `seek`, `size`, `position` and `truncate` are scaled by the element size, and `std.textio` writes and reads `real` values without losing precision.

## nvc-sv 0.17.1 - 2026-11-20
- `nvc-sv --scan` records virtual interfaces used in parameterised classes, so the files defining them are part of the build.

## nvc-sv 0.17.0 - 2026-11-20
- `std.textio` `read` of an integer or time value out of range (for example `2147483648`) returns `good = false` (or the usual read error when there is no `good`) instead of stopping the simulation with an overflow.
- VHPI names of array elements with an ascending range that does not start at 0 are right (`ram(16)`, not `ram(-16)`).

## nvc-sv 0.16.6 - 2026-11-19
- Clocking-block outputs can drive nets, and a default clocking block applies its default input and output edge skews.
- Named arguments in a call inside `always_comb`.
- `export "DPI-C"` inside generate blocks.
- `pkg::cls#(...)::member` (a member of a parameterised class selected through a package).
- Enum literals can be named hierarchically.
- A `bind` into a module with no instances is no longer an error.
- `force` of a value that uses a subroutine argument.
- nvc-sv implements all of UVM's DPI routines (HDL back door, regular expressions, command line), so UVM can be compiled without any `*_NO_DPI` define.

## nvc-sv 0.16.5 - 2026-11-19
- An array variable initialised from another array, a slice or a function returning an array now gets every element; before, only the last element was copied and the rest stayed undefined (wrong results in 0.16.4 and earlier).
- Constant `$sformatf` with `%p` of arrays, structs, enums, queues, dynamic arrays and associative arrays matches the runtime output.
- `foreach` over hierarchical arrays (instances declared later, generate blocks, inner dynamic dimensions) and methods on selected elements of hierarchical arrays.
- `new` assigned to a hierarchical name.

## nvc-sv 0.16.4 - 2026-11-19
- `$sformatf` with constant arguments can be used in a constant expression, including `%m`, which gives the hierarchical name of each instance.
- An `always_comb` or `always_latch` with no sensitivities runs once at time 0 without a warning.
- A variable output port is no longer merged with its actual when the actual is forced, so a force outside the instance does not change the value inside.

## nvc-sv 0.16.3 - 2026-11-18
- No simulator changes; toolchain release 0.16.3.

## nvc-sv 0.16.2 - 2026-11-18
- A VHDL real generic can be set from a Verilog `real`, `realtime` or untyped real parameter, and an integer value given for a real generic (or a real one for an integer generic) is converted.
- A generic of a component that cannot be mapped to the Verilog parameter is reported once for each generic of the component rather than at every instance.
- A record generic with a default value no longer crashes the elaboration.

## nvc-sv 0.16.1 - 2026-11-18
- A null waveform (`s <= null after 1 ns`) is accepted for a signal parameter of a subprogram, and a null transaction on a wide guarded signal no longer crashes the simulation.
- A block configuration may contain `use` clauses.
- A generate block can be written directly as a module item in Verilog without a surrounding `generate` region, and a duplicate generate block name in the same scope is now an error.
- A delay followed by an unsized number (`#1 'b1`) no longer takes the delay as the size of the number.
- A VHDL component bound to a Verilog module may omit the outputs of the module.
- A Verilog string parameter can set a VHDL generic of an enumeration type (including `boolean`).
- Installing OSVVM with `--install` starts from a fresh build index, so it also works when no library was installed before.
- The Linux archive includes `lib/pkgconfig/nvc-sv.pc` for building VHPI plugins.
- A container image with the command-line toolchain, `ghcr.io/chgentso/nvc-sv:<version>` (also `latest`), is published with each release: `docker run --rm -v "$PWD:/work" -w /work ghcr.io/chgentso/nvc-sv:latest nvc-sv --version`.

## nvc-sv 0.16.0 - 2026-11-18
- The program is now called `nvc-sv` and the toolchain has its own version, 0.16.0, reported first by `--version`: `nvc-sv 0.16.0 (based on nvc 1.24-devel)`.  When started through a link called `nvc` the first line is `nvc 1.24-devel (nvc-sv 0.16.0)`, as tools that parse the upstream format expect.
- The installed files are in `lib/nvc-sv`, `libexec/nvc-sv`, `share/nvc-sv` and `include/nvc-sv` (with `nvc-sv.pc`, `nvc-sv.1` and the completion script `nvc-sv`), so nvc-sv does not share any file with an upstream nvc and both can be installed in one prefix.  The user libraries of `--install` are now in `~/.nvc-sv/lib`: libraries installed by an earlier version in `~/.nvc/lib` are not used and must be installed again.
- An installed tree can be copied to another place: the libraries, scripts and data are found relative to the program (`../lib/nvc-sv`, `../lib64/nvc-sv`, `../libexec/nvc-sv`, `../share/nvc-sv`) before the directories chosen when it was configured.
- Each variable `NVC_<NAME>` can also be set as `NVC_SV_<NAME>`, which wins when both are set.  Models reading the environment with `std.env.getenv` see the real variables.
- Crash reports point to the issue tracker of this fork.

## nvc-sv changes before 0.16.0 (internal builds, not released)
- `--netlist` writes an unpacked array (or a VHDL array of arrays or records) of more than 65536 bits as a Yosys style memory in the `memories` section of its module (`width`, `start_offset`, `size` and, for several dimensions, the attribute `dims`) instead of a list of bit numbers.  It has no entry in `netnames`, the pins of cells that would carry its bits are left out, and the cell has the attributes `memories_read`, `memories_written` or `memory_ports` (`port=memory`) instead.
- An error that `--relaxed` would accept or downgrade to a warning now has the hint that says so in every case, and the JSON messages of `--messages=json` carry `"relaxable":true` for it so that tools can offer the option.
- With `--relaxed`, an unconstrained port may have a default value such as `(others => '0')` which has no index range of its own: this gives a warning and the port takes the range of its actual.  An unconnected port with such a default is still an error.
- The pins of a `--netlist` cell and the order of merged ranges no longer depend on memory addresses, so the output is the same for the same design from one build of `nvc` to the next.
- The `--load` option can be repeated to load several VHPI or VPI plugins, in command line order, rather than only the last one.  The startup routines of each library are run before the next library is loaded.
- An empty `NVC_LIBPATH` or empty entries in it no longer crash `nvc`.
- Code coverage (`--cover`) now works for Verilog and SystemVerilog and for designs which mix them with VHDL.  Each module instance and generate block is a coverage scope at its path in the hierarchy, such as `top.g[0].u`, with statement and branch items for the procedural statements, continuous assignments, `if` conditions, `case` items and conditional operators of its body and of the functions and tasks declared in it.  A VHDL entity instantiated from Verilog, or a Verilog module bound to a VHDL component, is one scope at the place of the instance instead of a separate root.  Toggle coverage counts each bit of the nets, variables and ports of a module or generate block, and `// coverage off` and `// coverage on` comments, the coverage specification and exclude files, merging and the HTML report work for Verilog names.  Code in classes and packages is not yet covered.  The XML export marks the scope of a module instance with `kind="module"`.
- The Cobertura export no longer merges the lines of two blocks with the same name in different source files into one class, and the class of a generate statement is named without `((null))`.
- The new `sensitivity` lint rule reports a signal that a VHDL process with a sensitivity list reads but that is not in the list, with a fix that adds it.
- The new `--messages=json` global option prints each message of the analysis and elaboration phases as a line of JSON with the level, text, the rule for lint messages, the range of the primary location, related locations from the hints and, where a rule offers one, a fix as a list of text edits.  `--lint=list` prints the lint rules with their languages, phase and description.  See the manual.
- The new `--lint[=RULES]` global option reports legal but suspicious VHDL and Verilog code as warnings tagged with the name of the rule, such as `[lint:width]`.  The rules are `unused` (a signal, net or variable that is never read), `undriven` (one that is read but never assigned), `width` (a Verilog assignment, continuous assignment or port connection that truncates) and `latch` (an `always_comb` or `always @*` block or a VHDL process with a sensitivity list that does not assign a signal on every path).  `RULES` is a comma separated list such as `--lint=unused,width` or `--lint=all,-width`, and a comment `// nvc lint_off RULE` in Verilog or `-- nvc lint_off RULE` in VHDL on the line of a declaration or statement or the line before it suppresses a rule there.  Nothing is checked without the option.  See the manual for details.
- The hierarchical names of the instances at the boundary between Verilog and VHDL have one level for each instance: the `'path_name` and `'instance_name` of a VHDL object below a Verilog instance of an entity are `:top:u_child:s` and `:top:u_child@child(a):s` as for a VHDL instance, and the `%m` of a Verilog module bound to a VHDL component is `TOP.U_V` rather than `TOP.U_V.vmod`.  The same goes for the scopes of a waveform dump and for `--netlist`, which writes one module for each instance with the name of the entity or module in the attribute `unit`.
- The new `--black-box-missing[=LIB,...]` option, given when analysing and when elaborating, elaborates an instance of a unit that cannot be found as an empty black box instead of failing: a VHDL component that nothing is bound to (its ports are those of the declaration), a VHDL `entity lib.unit` instance (its ports and generics are inferred from the port and generic maps) and a Verilog module (ports from the named connections, `p0`, `p1`, ... for positional ones, with the widths of the actuals).  A list restricts it to units of those libraries.  Each unit is reported once as a note, the design cannot be run with `-r`, and `--netlist` draws the boxes as cells of the missing unit's name with the attribute `blackbox` and, for inferred ports, `inferred_ports`.
- The new `--scan` command prints, as one line of JSON for each source file, the design units the file provides and the units it requires, without needing any library, so that the order of analysis can be computed before anything is analysed.  It takes the same options as `-a`.
- The new `--symbols` option of `--scan` adds to each file's line of JSON the declarations in the file (ports, generics and parameters, signals, nets and variables, constants, types and their fields and literals, subprograms with their parameters, components, classes, modports, processes, blocks and instances) with the line, column and length of their names and the unit or scope that contains them, and the references to names, with the position of the declaration they resolve to where the parser could resolve it, or the name of the design unit they refer to.  It is meant for editors and language servers.
- The new `--netlist` command writes a block schematic of an elaborated VHDL, Verilog or SystemVerilog design as Yosys JSON for netlistsvg and other schematic viewers, with one module per instance, processes as cells, SystemVerilog interfaces as bundles of pins and record fields as nets.  Use `--top-only` or `--depth=N` to limit the levels written.  See the section NETLIST OUTPUT of the manual.
- The new `--evidence` option of `--netlist` adds what a clock domain analysis needs: an `evidence` object in each `$process` cell with the class of the process (`seq`, `comb`, `latch`, `mixed` or `other`), its clock pins and edges, asynchronous controls, and for each output the class, clock, the pins it depends on and whether it is a plain copy of one input, and the attributes of signals, ports, entities and architectures (`async_reg`, `keep`, `cdc_*`, ...) as strings.  It is filled in for VHDL processes and for Verilog and System Verilog processes (`always`, `always_ff`, `always_comb`, `always_latch`, continuous assignments and gates), and Verilog attribute instances such as `(* ASYNC_REG = "TRUE" *)` on modules, ports and declarations are kept and written as attributes.  A clock or asynchronous control also gives the netlist bits of the signal, so that one element or field of an array of records is told from the others in its pin, and a process or output that is approximate gives the `reasons`.  The output is unchanged without the option.
- Each cell and module of the `--netlist` output has a `generics` array with the type, the elaborated value and whether the instantiation overrode the default for every generic or parameter, in addition to the textual `parameters` object.  The values of a VHDL entity instantiated from Verilog are included.
- A VPI application can call `vpi_nvc_connections` (declared in `vpi_ext_nvc.h`) to find what drives a signal or a range of it, for VHDL and Verilog alike: the processes with their kind, instance and source location, the signals on the other side of port connections, and forces.  Direct-mapped VHDL input ports, which are merged with the signal they are connected to, are reported as port connections too.
- System Verilog packages, interfaces and virtual interface types declared in another library are found on the library search path, such as one given with `-L`, when the unit is not in the work library, so a precompiled UVM library can be used with `import uvm_pkg::*;`.  The error for a missing package lists the libraries searched.
- `vpi_get(vpiTimeUnit, obj)` and `vpi_get(vpiTimePrecision, obj)` work for a variable or net and give those of the scope that contains it, which is the unit of the value of a `time` variable.
- A VPI `cbValueChange` callback can be registered on values held in memory rather than in signals: members of unpacked structures, elements of unpacked arrays, whole structures and arrays, string variables and package variables.  The model compares such an object with its previous value when the delta cycles of a time step have settled, so the callback is called once per time step with the final value and changes that cancel out within a time step are not reported.
- The System Verilog classes of a design are visible through the standard VPI class model: variables of a class type are `vpiClassVar` in `vpiVariables` of instances, packages and processes, `vpi_get(vpiObjId, var)` is the number of the object, `vpi_handle(vpiClassObj, var)` is the object, with `vpiVariables` for its properties including inherited ones, and `vpi_handle(vpiClassTypespec, ...)` its declared or dynamic class, whose static properties are its variables.  Dynamic arrays, queues and associative arrays are `vpiArrayVar` with a `vpiArrayType`.  The extension functions `vpi_nvc_object_members`, `vpi_nvc_dynamic_type`, `vpi_nvc_object_valid`, `vpi_nvc_object_at` and `vpi_nvc_pin` in `vpi_ext_nvc.h` read all the properties of an object in one call, validate an object address and keep an object alive while a debugger holds it.
- The new `--surfer` run option loads the nvc-surfer plugin and has it start the Surfer waveform viewer, connected to the simulation.
- The new `--wave-flush` run option makes the FST file written by `--wave` readable while the simulation runs, by periodically writing a complete copy of the dump so far.
- The VHPI property `vhpiLineNoP` gives the line of a declaration.
- A VPI application can call `vpi_nvc_set_diag_cb` (declared in `vpi_ext_nvc.h`) to be told about every VHDL assertion or report message and every Verilog severity task or failing assertion, with its severity, text and source location.
- The names and values of the constants of a System Verilog enumeration type are available through VPI: `vpi_handle(vpiTypespec, var)` gives a `vpiEnumTypespec` and `vpi_iterate(vpiEnumConst, typespec)` its constants.
- System Verilog `import "DPI-C"` functions and tasks can now be called.  The
  shared libraries which contain them are given with the new `--sv-lib`
  option, which can be repeated, and the C functions are called with `int`,
  `byte`, `shortint`, `longint`, `real`, `shortreal`, `bit`, `logic`,
  `string`, `chandle` and packed vector arguments, including output and
  inout arguments.  The UVM `uvm_hdl_*` and `uvm_re_*` routines are built in
  so the UVM library no longer needs `UVM_NO_DPI`.  `export "DPI-C"`
  functions and tasks of modules and packages can be called back from C, with
  `svGetScope`, `svSetScope`, `svGetScopeFromName` and the other scope
  functions of `svdpi.h`.
- A System Verilog `$error` task now counts as a severity `error` assertion
  failure: the simulation exits with a non-zero status unless
  `--exit-severity` is set to `failure`, and with `--exit-severity=error` it
  stops at the first `$error`.  `$fatal` already exited with a non-zero
  status.
- System Verilog `final` procedures now run once at the end of simulation:
  after `$finish`, `$stop` or `$fatal`, when there are no more events, and
  at the `--stop-time`.  They are also allowed in programs, and delays or
  event controls inside them are rejected.
- Added experimental support for System Verilog classes with inheritance
  and virtual methods, interfaces and virtual interfaces, queues, dynamic
  arrays, strings, mailboxes, events inside structures, `fork` with
  `join_none`, and `ref` arguments.
- Types declared in a VHDL package can be imported into System Verilog and
  VHDL ports with record types can be connected from Verilog.
- Hierarchical references from Verilog can read `std_logic` signals in VHDL
  instances.
- A Verilog module can now be instantiated directly with `entity work.name`.
- Fixed comparing two-state Verilog values which gave an unknown result.
- Fixed values of implicit enum names following an explicit value.
- Fixed parsing of `if` generate with an instance and no `begin`.
- Fixed lexing of the PSL `until!_` operator in PSL comments.
- Fixed PSL `before` and `before!` properties which did not report a
  failure when the right hand operand held first.
- Fixed a crash when a PSL clock expression is a call to `rose` or `fell`.
- Fixed a crash when the argument of the PSL `prev` function is a record.
- Fixed a crash when the value set of the PSL `nondet` function contains
  non-literal static expressions.
- Fixed a crash when a parameter of a PSL parameterised SERE is used in
  an expression.
- Fixed a crash when a VHDL-2008 condition or a PSL Boolean names a
  design unit.
- A PSL repeated SERE such as `{a}[*2]` is now accepted as the left hand
  operand of a suffix implication and the operand of `never` and
  `eventually!`.
- The operands of the PSL built-in functions `prev`, `next`, `stable`,
  `rose` and `fell` can now contain the logical operators `and` and `or`.
- Fixed the PSL repetition `r[*]` which only matched the empty sequence,
  and the concatenation of a repetition that matches the empty sequence
  such as `{a; b[*]; c}`.
- The right hand operand of a PSL implication or Boolean `or` is no longer
  evaluated if the left hand operand determines the result.
- A PSL `default clock` declaration in a block now takes precedence over
  the declaration in the enclosing region.
- The PSL built-in functions `prev`, `rose`, `fell` and `stable` now accept
  an explicit clock argument, `prev` and `stable` accept a value of any
  type, and `nondet_vector` is supported.
- Added support for the PSL `ended` built-in function.
- Added support for the PSL SERE operators `|`, `&`, `&&` and `within`.
  Every match of a sequence in a `cover` directive is now reported.
- Added support for PSL parameterised SEREs (`for i in {...} : && {...}`).
- PSL clock expressions can now be used on SEREs and properties nested
  inside other properties.
- Added support for PSL `next_a` with a non-Boolean operand and for
  `next_event`, `next_event_a` and `next_event_e` and their strong forms.
- Fixed the PSL `until!` and `until!_` operators which did not report a
  failure if the right hand operand did not hold before the end of the
  simulation, and the evaluation of `until` when both operands hold.
- Added support for the PSL logical `and` of temporal properties,
  replicated properties (`forall` and `for i in {...} : and (...)`) and
  the LTL operators `X`, `X!`, `F`, `G`, `[f U g]` and `[f W g]`.
- The parameters of PSL replicated properties and SEREs can have an
  index range, as in `forall v(0 to 1) in boolean : ...`.
- Added support for PSL strong sequences `{r}!`.
- PSL properties outside the simple subset with a logical `or` of two
  temporal properties or a logical `not` of a sequence are now checked
  in simulation with a warning.
- Added support for PSL local variables and procedural blocks.  Each
  evaluation of a property in progress has its own copy of the local
  variables.
- Added more checks for PSL built-in functions and for the simple subset
  rules of the logical and LTL operators.
- PSL Boolean implication `->` and equivalence `<->` can now be used
  inside SEREs and as the operand of other PSL operators.  The operators
  of PSL properties are now parsed with the correct precedence.
- Added support for parameterised PSL sequence and property
  declarations and instances.
- PSL `assume` directives are now checked in simulation and the
  `restrict`, `restrict!` and `fairness` directives are accepted.
- PSL sequence and property declarations and the `assume`, `restrict`
  and `fairness` directives can now be written directly in VHDL-2008
  without using `--psl` comments.
- Added support for PSL verification units (`vunit`, `vprop` and
  `vmode`) that are bound to a design entity, architecture or instance.
- PSL verification units without a binding can now be bound with the
  VHDL-2008 `use vunit` verification unit binding indication in a
  configuration declaration, component configuration or configuration
  specification, inherited with `inherit`, or instantiated in another
  verification unit.  The instance path of a binding may now pass
  through block and generate statement labels and component instances.
- Fixed crashes when a PSL property declaration contains HDL operators
  or a PSL fairness statement is simulated.
- The `'IMAGE` and `to_string` of an enumeration literal that is an
  extended identifier now preserve the case and double any reverse
  solidus inside the identifier, and `'VALUE` accepts that format.
- Arrays and records of protected types and of file types are now
  supported in VHDL-2019 (LCS-2016-014).
- Access types may designate composites of protected types in VHDL-2019
  (LCS-2016-014a).
- Protected types may have a generic clause in VHDL-2019 and can be
  instantiated with a protected type instantiation declaration or with
  a generic map aspect in a variable declaration or access type
  definition (LCS-2016-034).
- An allocator for an access type that designates an uninstantiated
  protected type can have a generic map aspect, and method calls
  through the access value are dispatched to the object created in
  VHDL-2019 (LCS-2016-014a).
- Anonymous types in interface declarations are now supported in
  VHDL-2019: the implicit generic types are inferred from the actuals
  at each call or instantiation (LCS-2016-016).
- Added the `'SIGNAL` attribute and the `'EVENT` attribute for labelled
  PSL directives, and implemented the `PslIsCovered`, `PslAssertFailed`,
  `ClearPslState`, `SetPslCoverAssert` and `GetPslCoverAssert`
  subprograms in `STD.ENV` for VHDL-2019 (LCS-2016-043).
- Implemented `PslIsAssertCovered` in `STD.ENV`, and after
  `SetPslCoverAssert(TRUE)` the `PslIsCovered` function also requires
  every PSL assert directive to be covered (LCS-2016-050).
- Added support for instantiating VHDL entities from Verilog modules in
  mixed language designs.  Ports may be of mode `in`, `out`, `buffer`,
  or `inout` and of type `std_ulogic`, `std_logic`, `bit`, `integer`, or
  a one-dimensional array of one of those types including `unsigned` and
  `signed`.  Generics may be of integer, `boolean`, `real`, `string`, or
  bit vector type and are set by parameter overrides in the Verilog
  instance.
- Verilog module instances are now resolved in any library on the
  library search path, not just the library of the enclosing unit.

## Upstream nvc changes after 1.23.0 (merged into nvc-sv up to 2026-12-07)
- Logical operators on arrays and IEEE vectors now emit a warning if
  their operands differ in length (from @NikLeberg) (#1667).
- Added basic support for Verilog `$setup`, `$hold`, `$recovery`, and
  `$removal` timing checks (from @Blebowski).
- Added a `pkg-config` configuration file to aid locating the VHPI
  headers (from @gsmecher).
- Environment variables with braces like `{ENV}` are now supported in
  the analysis `-f` file list (from @mak-gitdev).
- Array aggregates with a non-locally static choice and an `others`
  choice are now accepted with `--relaxed` (#1637).
- `process(all)` sensitivity list construction now correctly checks
  all nested subprograms instead of only procedures (#1721).
- Signed integral operands of Verilog expressions mixed with real
  operands are now converted to real as signed values.
- Fixed a JIT bug where sign extension of a Verilog vector could
  corrupt the value used by later expressions.
- Added support for Verilog `force` and `release` statements and partial
  support for deprecated procedural `assign` and `deassign` (#1676).
- Fixed a crash when a Verilog user function call or cast is used as a
  system task argument.
- New `--no-timing-checks` elaboration option disables VHDL VITAL and
  Verilog timing checks (from @Blebowski, #804).
- Various fixes and improvements to Cobertura coverage export (#1684).
- Added some basic checks for VITAL compliant models.
- Several other minor bugs were resolved (#1678, #1718, #1685, #1726,
  #1730, #1722, #1724, #1764, #1770, #1779, #1780, #1783).

## Version 1.23.1 - 2026-10-28
- Fixed a crash after a severity `failure` assertion failure during
  elaboration.
- Aliases of globally static names are now correctly treated as globally
  static themselves (#1683).
- Fixed connecting VHDL `std_logic_vector` signals to System Verilog
  `input logic` ports in mixed language simulation (#1681).
- Fixed a crash when a PSL directive has an inline clock expression
  (#1693).
- PSL declarations are now accepted in generate blocks (#1694).
- Several other minor bugs were resolved (#1663, #1672, #1668, #1670,
  #1686, #1687, #1692, #1695, #1700, #1707).

## Version 1.23.0 - 2026-09-19
- Added basic support for System Verilog assignment pattern expressions.
- Added support for randomised signal initialisation using a bundled
  VHPI plugin.  This is useful for finding reset issues, see the manual
  for details (from @Blebowski).
- Added support for System Verilog procedural assertions.
- Fixed an issue where VHPI could not iterate the constraints of objects
  declared with an unconstrained subtype (#1632).
- Fixed several cases where `--preserve-case` would cause incorrect
  behaviour (#1641).
- Added support for System Verilog sized casts (#1640).
- The value of `'instance_name` for subprograms no longer includes
  spaces between parameters in the signature (#1648).
- Fixed a critical bug which could cause garbage collection to deadlock
  with background JIT threads (#1649).
- Fixed a bug where toggle coverage of a port could be incorrectly
  excluded as unreachable when `--cover=exclude-unreachable` was used,
  even though the port was actually driven (#1639).
- Several other minor bugs were resolved (#1638, #1636, #1579, #1647,
  #1658).

## Version 1.22.1 - 2026-08-01
- Waveform dumping now dumps multiple top units instead of only the first
  elaborated unit.
- Fixed incorrect statement coverage in `--per-file` report when two
  instances of the same entity have different generic values (#1567).
- Fixed a regression which caused a crash when using `vhpi_put_value` on
  a selected name in a record with an unconstrained field (#1624).
- Fixed a regression where `'event` was not set properly when a signal
  was updated by a `vhpi_put_value` deposit twice in one delta cycle
  (#1626).
- Unpacked dimensions are now allowed in System Verilog port
  declarations (#1625).
- Several other minor bugs were resolved (#1621, #1627, #1629)

## Version 1.22.0 - 2026-07-22
- Added support for evaluating user function calls in Verilog constant
  expressions (#1518).
- VHDL architectures can now be specified on the command line with `-e
  entity(arch)`. The previous form `entity-arch` is still supported.
- Added support for default arguments in Verilog macros.
- Added support for `$info`, `$warning`, `$error`, and `$fatal`, Verilog
  system tasks.
- Elaboration now supports multiple top level design units (#1588).
- Verilog hierarchical references are now supported.
- External names are now allowed in the prefix of selected or indexed
  names (#1602, #1603).
- Verilog `disable` statements are now supported (#1605).
- Added the `$tcl_interactive` variable to distinguish `nvc -i` and `nvc
  --do` (#1608).
- Added support for VHPI `vhpiCbRepAfterDelay` callbacks (#1616).
- Several other minor bugs were resolved (#1587, #1594, #1409, #1597,
  #1599, #1600, #1596, #1569, #1607, #1610, #1590, #1609, #1612, #1606,
  #1613, #1614, #1595).

## Version 1.21.1 - 2026-06-20
- Fixed a regression which caused calls to an overloaded subprogram with
  the same name as an enclosing subprogram to be incorrectly reported as
  ambiguous (#1560).
- Fixed reading scalar `out` and `inout` parameters in VHPI foreign
  subprograms (#1570).
- Fix memory corruption when a record with unconstrained fields is
  allocated in a procedure (#1576).
- Fixed a crash when using the `'stable` attribute with a time
  expression referencing constants declared in a process (#1537).
- Added binary package for Ubuntu 26.04.
- Several other minor bugs were resolved (#1559, #1562, #1581, #1578).

## Version 1.21.0 - 2026-05-23
- Systems with emulated thread-local storage (in particular all MSYS2
  environments except Clang x64 and Clang Arm) are no longer supported
  due to performance issues.
- Verilog support is significantly improved, particularly in expression
  width determination, sign extension, and X-propagation.
- Local variables are now ignored in Verilog `@(*)` sensitivity lists
  (#1480).
- PSL `next_a` is now supported with simple expressions.
- Fixed several bugs related to concatenating arrays-of-arrays (#1534,
  #1539)
- Several other minor bugs were resolved (#1506, #1516, #1522, #1529,
  #1541, #1544, #1543, #1528, #1503, #1475, #1535, #1517).

## Version 1.20.1 - 2026-04-22
- Fix a crash while evaluating matching relational operator with
  constant arguments (#1495).
- Fixed several regressions in coverage report generation (#1490, #1494).
- Several other minor bugs were resolved (#1498, #1505, #1512, #1496).

## Version 1.20.0 - 2026-04-12
- The new `vhpi_ext_nvc.h` header contains definitions for proprietary
  VHPI extensions.
- Added a `vhpiRandomSeedP` property for `vhpiToolK` which returns the
  random seed for the simulation.
- VHPI now returns the correct bounds for arrays-of-records where the
  record has an unconstrained element (#1463).
- Optimisations for elaborating large Verilog netlists (#1461).
- Verilog modules in mixed language simulations are now present in VHPI
  using the vendor-specific `vhpiVerilogModuleK` class (#1473).
- The Verilog preprocessor now supports macros with arguments (#1402).
- The `NVC_PLUGIN_PATH` environment variable can be used to specify a
  list of directories to search when the argument to `--load` is not a
  valid path.
- Added support for VHDL-2019 extended ranges.
- Several other minor bugs were resolved (#1453, #1460, #1466, #1469,
  #1394, #1476, #1472, #1474).

## Version 1.19.3 - 2026-03-08
- VHPI value change callbacks for indexed names now work correctly (#1428).
- Added support for iterating physical unit declarations in VHPI (#1437).
- VHPI returns correct format for time and time_vector types (#1441).
- Terminal hyperlink ANSI escape sequences are no longer emitted if
  `NVC_COLORS=always` is set but the output is not a terminal (#1433).
- Several other minor bugs were resolved (#1431, #1438, #1446).

## Version 1.19.2 - 2026-02-22
- Fixed a crash when dumping a waveform `--dump-arrays` and the design
  contains a null array of records (#1420).
- Fixed an error when setting generics on the command line with `-g`
  after analysing with `--preserve-case` (#1421).
- Added support for reading physical types in `vhpi_get_value`.
- Fixed quoting issues which caused `nvc --install` to fail if the
  installation directory contained spaces (#1419).
- Several other minor bugs were resolved (#1422, #1424).

## Version 1.19.1 - 2026-02-07
- Fixed a fatal error when a design unit instantiated multiple times
  inside a generate statement contains a PSL assertion (#1400).
- Fixed a crash when no command line arguments are given (#1410).
- Fixed an issue where `library work` would incorrectly report an error
  when using the `--preserve-case` analysis option (#1413).
- Fixed a crash when a protected type is declared in an architecture
  that is instantiated multiple types (#1405, #1417).
- Fixed an "invalid container kind T_ELAB" fatal error when elaborating
  a component instantiation (#1404).
- Several other minor bugs were resolved (#1401).

## Version 1.19.0 - 2026-01-31
- PSL `next_e` and `next_e!` operators and the `nondet` built-in
  function are now supported.
- The `--precompile` elaboration option which was deprecated in the last
  release has been removed.  The related `--with-system-cc` configure
  option has also been removed.
- The `--stderr=none` option now prevents any diagnostic messages being
  printed to `stderr`, including those at `failure` severity (#1357).
- The VITAL and Synopsys packages are now compiled into the `ieee`
  library for VHDL-2019 (#1360).
- The new `--relative=DIR` analysis option saves all file names relative
  to `DIR`.  This can be useful to ensure reproducibility of binary
  libraries (#1359).
- Very large subprograms containing tens of thousands of operations can
  now be compiled (#1259).
- Added `-Werror` analysis option to escalate warnings into errors.
- Code coverage report style was improved and average coverage numbers
  are now printed after a run completes.
- Expression coverage reporting for multi-line expressions was improved.
- Fixed waveform dumping for arrays of enumerated types (#1362).
- The fractional part of `std.env.epoch` is now correct and `to_string`
  on `std.env.time_record` now displays months correctly according to
  ISO 8601 (#1381).
- Verilog support has improved significantly, with the ZipCPU FFT core
  now able to be simulated (#1336).
- Elaboration of large netlists is now significantly faster (#1331,
  #1341).
- Updated to OSVVM 2025.06a and UVVM 2025.11.28 for `nvc --install`.
- Several other minor bugs were resolved (#1237, #1350, #1351, #1353,
  #1366, #1372, #1333, #1388, #1393, #1396, #1395).

## Version 1.18.2 - 2025-11-19
- Fixed a mis-optimisation which would cause the result of `x * x` to be
  zero (#1338, from @Blebowski).
- Several other minor bugs were resolved (#1239, #1332, #1334, #1335,
  #1347, #1348).

## Version 1.18.1 - 2025-10-18
- Fixed a crash when compiling with AVX2 enabled (#1311).
- Calling `vhpi_get(vhpiBaseType, ..)` on a subtype with additional
  constraints such as `natural range 0 to 1` now correctly returns the
  `vhpiIntTypeDeclK` base type instead of another `vhpiSubtypeDeclK`.
- Fixed a crash when `release` is used with a record signal (#1313).
- Several other minor bugs were resolved (#1308, #1317, #1318, #1323).

## Version 1.18.0 - 2025-09-28
- Scheduling of blocking and non-blocking assignments in mixed-language
  simulation now more accurately reflects Verilog semantics (#1227).
- Aliases of component declarations are now allowed (#1276).
- Added missing check that partial associations appear in a contiguous
  sequence (#1254).
- The new `-I` analysis option adds search directories for the Verilog
  `include` directive.
- Fixed compatibility with LLVM 21.
- Fixed a crash when `--cover-file` is specified with a non-existent
  directory (#1287).
- The `-f` analysis option can now interpolate environment variables in
  the file list using `$var`.
- Constraints for variables and signals declared with partially
  constrained subtypes are now correctly propagated from the initial
  value (#1274).
- VHDL-2002 changes for buffer port connections are now implemented
  correctly (#1290).
- The `--precompile` elaboration option is deprecated and will be
  removed in the next release.  Please get in touch if you are still
  using this.
- Passing array `out` arguments using the non-standard `VHPIDIRECT`
  calling convention now works correctly (#1301).
- Several other minor bugs were resolved (#1253, #1269, #1277, #1279,
  #1280, #1281).

## Version 1.17.2 - 2025-08-22
- Fixed an issue where sub-elements of a port with `'converse` record
  mode view would have the wrong direction when the port was partially
  associated.
- Package instantiation declarations are now allowed in the entity
  declarative part (#1266).
- Fixed a crash when `'subtype` is applied to an array object with
  static bounds declared in another design unit (#1271).
- Several other minor bugs were resolved (#1257, #1260, #1262, #1264,
  #1267, #1270, #1272, #1273).

## Version 1.17.1 - 2025-07-26
- Fixed a build failure on Linux Arm64 (#1246).
- An `others` choice is now allowed in an unconstrained array aggregate
  if the `--relaxed` option is passed and the aggregate appears in one
  of the contexts where the VHDL-2019 "function knows vector size"
  feature applies (#641, #1175).
- VHPI handles have been made more robust.  A user-visible effect of
  this change is that handles with distinct pointer values may refer to
  the same object.  Always use `vhpi_compare_handles` to compare handles
  rather than comparing the value of the handles directly.
- Type marks like `arr(index)'subtype` are now parsed correctly (#1245).
- Several other minor bugs were resolved (#1249).

## Version 1.17.0 - 2025-07-12
- Updated to OSVVM 2025.02 and UVVM 2025.04.18 for `nvc --install`.
- Added `--merge-mode` option to control behaviour when merging
  non-equal coverage databases.
- `generate` statements now create separate hierarchy in the code
  coverage report
- Fixed "unit is too big to compile" error with very large number of
  signals (#1200).
- Just-in-time compilation is now the default and the `--jit`
  elaboration option has no effect.  Use `--precompile` to restore the
  previous behaviour.
- Fixed a crash when `set_cover_scope_name` from `nvc.cover_pkg` was
  called with coverage disabled (#1218).
- Code coverage reports now contain the source files instead of
  referencing them (from @Blebowski).
- The `--ieee-warnings` option now supports `off-at-0` to suppress
  warnings only in the first time step (from @supleed2).
- Top-level generics can now be set to hexadecimal values from the
  command line using `-g name='X"12"'`.  The value must be escaped or
  quoted to avoid the double quotes being interpreted by the shell.
- Fixed a crash when ports with view mode indications are partially
  associated in a port map (#1208).
- Files declared in impure functions are now closed after the `return`
  expression has been evaluated rather than before (#1229).
- Added missing slice direction check at runtime (#1231).
- Several other minor bugs were resolved (#1220, #1233, #1234, #1239).

## Version 1.16.2 - 2025-06-11
- Fixed a crash when an entity uses VHDL-2019 enhanced type generics and
  sub-elements of a port with a generic array type are associated
  individually (#1201).
- Fixed an issue where some `generate` statements were inaccessible from
  VHPI (#1213).
- Several other minor bugs were resolved (#1202, #1204, #1212).

## Version 1.16.1 - 2025-05-12
- Fixed an elaboration failure where generic names differ in case
  between entity and component and the files were analysed with
  `--preserve-case` (#1195).
- Fixed a crash when expression coverage is enabled and a port is
  associated with a non-static expression (#1194).
- Fixed a debug assertion failure when initialising an array with more
  than 2**32 elements (#1196).
- Fixed a crash when concatenating unconstrained arrays of arrays
  (#1199).

## Version 1.16.0 - 2025-04-21
- Added support for PSL `prev()`, `stable()`, `rose()` and `fell()`
  built-in functions (#1135).
- Signals can now be read and passed to subprograms during elaboration
  and the effective value is the default value associated with the
  signal.  This behaviour is not defined by the LRM but matches all
  other simulators (#1144).
- MSYS2 binary packages are no longer provided with releases as these
  become out-of-date too quickly.  Windows users should instead download
  the self-contained MSI package.
- The Ubuntu binary packages for releases now have predictable names
  without the git commit hash (#1131).
- Improved error messages when design units have circular dependencies
  or depend on obsolete design units (#1152).
- Toggle coverage count is displayed correctly for unreachable constant
  driven toggle bins and transitions from `X` are counted with
  `--count-from-undefined` instead of just `U`.
- Added an experimental `--preserve-case` analysis option to retain the
  original spelling of VHDL identifiers (#723).
- `--ieee-warnings` is now a global option and should be placed before
  the `-r` command.  Passing it to the `-r` command is still supported
  but deprecated and may not take effect in some situations (#1151).
- Fixed a crash when a partial association in a port map has a
  conversion function (#1161).
- Improved the formatting of the `--help` output.
- The GitHub Action has been renamed from `nickg/setup-nvc-ci` to
  `nickg/setup-nvc`, although the old name should redirect to the new.
- A Docker image was added at `ghcr.io/nickg/nvc` (#1165).
- Unconstrained input ports can now be constrained by the result subtype
  of a conversion function (#1171).
- Type marks are now allowed in the prefix of selected names in relaxed
  mode (#1173).
- Added the `nvc.random` random number generation package and `--seed`
  argument for deterministic results.
- Added support for PSL `union` operator (from @Blebowski).
- The implementation of concatenations has been reworked fixing several
  bugs (#1178).
- Added support for conditional force assignment (#1185).
- Access and file types are now supported in VHPI (#1192).
- Fixed a crash when open actual was used for formal parameter without
  default.
- Several other minor bugs were resolved (#1174, #1159, #1177, #1191,
  #1188).

## Version 1.15.2 - 2025-03-01
- Fixed invalid LLVM IR generation which could cause a crash with LLVM
  14 (#1145).
- Functional coverage is now reported correctly when summing from nested
  hierarchies (#1154).
- External names can now be the target of concurrent signal assignment
  statements (#1156).
- Fixed a crash when packages are passed through multiple layers of
  generics.
- Fixed a crash when a record subtype has a partially constrained
  element (#1155).
- Fixed wrong result of VHDL-2019 `std.env.file_path` when the source
  file was analysed using a relative path (#1162).
- Fixed a crash when `'last_event` or `'last_active` is used with a
  record type (#1164).

## Version 1.15.1 - 2025-01-22
- Fixed a crash when a subprogram is called with too many named arguments
  (from @NikLeberg) (#1091).
- Fixed a crash when a constant record aggregate has a null array
  element (#1137).
- Fixed a regression that caused some array aggregates to be incorrectly
  reported as ambiguous (#1138).
- The Windows installer now bundles the Tcllib library (#1136).
- Fixed a bug where PSL directives in comments were parsed incorrectly
  when split over multiple lines (#1135).

## Version 1.15.0 - 2025-01-11
- `--load` is now a global option and should be placed before the `-r`
  command.  This allows VHPI foreign subprograms to be called during
  elaboration (#988).
- The `--per-file` coverage report option outputs code coverage reports
  for each source file instead of each instance (#823).
- The new `--check-synthesis` analysis option warns when signals are
  missing from process sensitivity lists.
- Fixed a crash when a generic subprogram is associated with `open`
  (#1025).
- Added a functional coverage API in `nvc.cover_pkg` that can be used by
  external frameworks such as OSVVM to define cover points.
- Added `threshold-<value>` option for coverage to set minimal count a
  coverage bin must reach to be reported as covered.
- Added a warning for potential infinite loops in processes without
  sensitivity and lacking any wait statements (from @NikLeberg).
- Selected names can now be to register value change callbacks with
  `vhpi_register_cb` (#1045).
- Removed the limit on the maximum number of parameters that can be
  passed to a VHDL subprogram (#1036).
- The new `--no-save` analysis option parses and checks the input files
  but does not save the working library to disk.  This is a replacement
  for the `--syntax` top-level command which is now deprecated.
- The coverage database file name has changed to `<toplevel>.ncdb` in
  the current working directory and this can now be customised with the
  new `--cover-file=` elaboration option.  Attempts to access the old
  file name inside the library directory will be redirected to the new
  location, with a warning.
- Partial association of ports with interface views now works correctly
  (#1074).
- Added support for PSL suffix implication, SERE repetition, and SERE
  fusion.
- Nested arrays more than two levels deep can now be dumped in FST
  format (#1071).
- Added support for package external names (#1072).
- Fixed parser hang for bit string literals (from @NikLeberg).
- Fixed a crash on an illegal package definition inside an interface.
- Comping the Vivado vendor libraries with `nvc --install vivado` is now
  around 2x faster and analysing files with many dependencies is up to
  an order of magnitude faster (#1098).
- The `--jit` elaboration mode now works on Windows-on-Arm systems.
- `vhpi_assert` now behaves the same as VHDL `assert` for the purposes
  of determining the simulation exit code and early termination (#1060).
- The `'driving_value` attribute now works correctly with record types.
- Added basic support for `'instance_name`, `'path_name` and `'simple_name`
  attributes of generate block labels (from @NikLeberg) (#1125).
- Comments are now parsed correctly inside PSL directives (#1129).
- Updated to OSVVM 2024.11 and UVVM 2024.10.08 for `nvc --install`.
- Several other minor bugs were resolved (#1038, #1057, #1067, #1124).

## Version 1.14.2 - 2024-11-23
- Fixed a crash when `'last_value` is used with record types (#1043).
- Fixed a crash when a process sensitivity list contains an external
  name and the process is elaborated before the object referenced by the
  name (#1062).
- Fixed parser hang for integers in scientific notation (from @NikLeberg).
- Fixed a platform detection issue that caused JIT code loading to fail
  on Apple silicon macOS (#1069).
- The `STD_INPUT` and `STD_OUTPUT` files can now be opened and closed
  multiple times (#1079).
- Fixed a crash when a subtype is used for an aggregate element
  association range choice which associates an array slice (#1080).
- Several other minor bugs were resolved (#1038, #1055).

## Version 1.14.1 - 2024-10-26
- Fixed an error when using the `work` library alias and the working
  library has the same name as design unit being analysed (#991).
- Added a check for illegal references to signal or variable external
  names inside pure functions (#1010).
- Added a check that the parameter of `'stable` and other implicit
  signal attributes is a static expression (#1018).
- Fixed an elaboration crash when an external name is passed to a
  procedure (#1029).
- Record subtype constraints can now be accessed over VHPI (#1035).
- Several other minor bugs were resolved (#1017, #1020, #1030, #1040).

## Version 1.14.0 - 2024-09-22
- Waiting on implicit `'stable` and `'quiet` signals now works
  correctly.
- Updated to OSVVM 2024.07 and UVVM 2024.07.03b for `nvc --install`.
- Added a warning when an inner declaration hides an outer declaration
  in a way that is likely to be unintentional (#905).
- The `-c` sub-command for coverage is deprecated and replaced with
  separate `--cover-report` and `--cover-merge` commands.  See the
  manual for details.
- The argument to the `--cover-export` command is now the path to a
  coverage database file instead of a top-level unit name.
- The `--force-init` command which was deprecated in the 1.7 release has
  been removed.
- Coverage exclude files now support `fold` command to merge coverage
  data from independent sub-hierarchies (from @Blebowski).
- FSM state coverage bin renamed from STATE to BIN_STATE.
- A signature is now allowed in the formal part of generic map
  associations in VHDL-2019 mode.
- `use lib.pack.all` no longer makes the bare package name `pack`
  potentially visible.
- Very limited initial Verilog support has been added, including the
  ability to instantiate vendor-supplied UDPs from VHDL.
- Fixed a regression which caused parse errors for some concurrent
  assertion statements (#956).
- Arrays-of-arrays with `downto` direction are now dumped in the correct
  order (#957).
- Fixed incorrect result of `'event` and `'active` where the prefix is
  an array of records.
- Fixed a crash when the `'stable` attribute is used with a record type
  (#960).
- Conversion functions applied to individual record elements in a port
  map now work correctly (#963).
- External name elaboration order checks were overly strict (#964).
- Associating a signal with an `out` or `inout` parameter in a procedure
  that is not within a process now produces an analysis error rather
  than crashing at runtime (#965).
- The `--dump-arrays` option now takes an optional argument to specify
  an upper limit on the length of nested arrays to dump (#959).
- Matching `case?` statements are now checked for duplicate and missing
  choices at analysis time (#966).
- Limited maximum instantiation depth to prevent crashes due to stack
  overflow when elaborating a design that has unbounded recursive entity
  instantiation (#969).
- Physical subtype ranges and 64-bit integer types are now handled
  correctly by VHPI (#978).
- Added support for generic map on subprogram call in VHDL-2019 and
  improved support for array type generics.
- Optimised emission of FST initial signal values which also fixes a
  potential crash (#979).
- Added checks for duplicate attribute specification (#977).
- Several other minor bugs were resolved (#961, #962, #971, #975, #985).

## Version 1.13.3 - 2024-08-24
- Type checking was not performed correctly for conversion function
  actuals in port maps (#945).
- Fixed a crash with signal aliases inside an instantiated generic
  package (#946).
- Fixed random crashes when the simulation heap size is eight gigabytes
  or larger (#949).
- Fixed a crash when a constant array with unconstrained element type is
  initialised with an aggregate (#954).
- External names in concurrent assertion statements and PSL assertions
  are now parsed correctly (#952).
- Several other minor bugs were resolved (#942, #943, #950, #951, #953).

## Version 1.13.2 - 2024-08-11
- Fixed an incorrect bounds check error when a constant declaration has
  a partially constrained type (#932).
- Elaboration of large designs on Windows no longer fail with linker
  errors due to excessive command line length.
- Fixed a bug which prevented VCD files from being generated on Windows
  systems using the UCRT runtime library (#637).
- Fixed a crash when the type of a qualified expression is an
  unconstrained array-of-array (#934).
- Fixed random segmentation fault when the simulation heap size is
  larger than four gigabytes (#935).
- Fixed an incorrect ambiguous subprogram error when using the 1993
  standard and calling a subprogram via a selected name such as
  `ieee.numeric_std."="`.

## Version 1.13.1 - 2024-07-25
- Windows installer was missing some standard library files.
- Fixed a regression where generics and ports could not be referenced in
  external names (#921).
- Fixed a crash when an unconstrained port with a default value is
  associated with `open`.
- Fixed a duplicate symbol linker error with some uses of the `'delayed`
  attribute.
- Fixed a crash when an aliased subprogram is matched by a generic
  subprogram `<>` (#924)
- Fixed a crash when a generic package containing a subprogram is passed
  to an entity package generic (#925).
- Fixed an intermittent "failed to suspend thread" fatal error on macOS
  (#922).
- Fixed a crash when a shared variable is declared inside an
  instantiated generic package in 2019 mode (#923).
- Fixed a crash when a port with unconstrained array-of-record type is
  associated with a signal that has a static subtype.
- Fixed incorrect longest static prefix calculation for array slices
  containing `'length`, `'left`, `'right` and similar attributes (#930).
- Fixed wrong result when slicing a generic that has an unconstrained
  array type (#931).

## Version 1.13.0 - 2024-07-13
- Type and package generics now work correctly with components and
  configurations (#883).
- Fixed a crash when a matching `case?` alternative contains multiple
  choices (#890).
- Implemented VHPI support for package declarations and `vhpiPackInsts`
  iterators (#891).
- Signatures in attribute names are now parsed correctly (#892).
- Attribute specifications for `all` are now parsed correctly (#889).
- Predefined `"="` and `"/="` operators are no longer declared for file
  types.
- Alias of packages now work correctly (#893).
- Stricter checking of identifiers to reject those with multiple
  consecutive underscores or trailing underscores (from @typingArtist).
- Stricter checking for subprograms, deferred constants, and protected
  types referenced before their corresponding body or full declaration.
- Decimal physical literals like `8.2 ms` are now correctly rounded (to
  `8200 us` in this case) when they are converted to the base unit
  (#899).
- External names can now be passed as `signal` actuals to subprograms
  (#900).
- Fixed a crash when branch coverage is enabled and an if-statement
  contains a `return` (#903).
- The `NVC_CONCURRENT_JOBS` environment variable can be used to scale
  the number of worker threads NVC creates based on the number of
  concurrently executing simulations.
- Fixed a crash when certain attributes such as `'val` are used in the
  target of a signal assignment statement (#908).
- Signals in packages are now dumped to the FST file (#901).
- Function interface declarations can now be `pure` or `impure` (#917).

## Version 1.12.2 - 2024-05-15
- Fixed a crash when `'transaction` is used with a record type.
- Fixed a compatibility issue with LLVM 18 that could cause an illegal
  instruction exception when the `--jit` elaboration option is used
  (#887).

## Version 1.12.1 - 2024-05-09
- Fixed a crash when a process contains a `force` or `release`
  assignment inside a `process (all)` statement (#877).
- Fixed a crash creating a waveform dump with `--dump-arrays` and the
  design contains an array-of-array-of-records (#878).
- Fixed a spurious error when a type declaration from a package generic
  is used in a port list (#881).
- Fixed an assertion failure when a procedure declared within a `process
  (all)` assigns to a signal (#882).
- Added a missing check for illegal assignment to external signal name
  outside a process (#884).
- Fixed a crash while printing diagnostic information when the
  simulation delta cycle limit is reached (#885).
- Generic actuals no longer need to be globally static, which was never
  required by the LRM (#886).

## Version 1.12.0 - 2024-04-07
- The `--jit` elaboration option no longer requires `--no-save`.
- Fixed a crash when subtype bounds depend on a package instance generic
  (#815).
- Fixed various issues in the implementation of guarded blocks and
  disconnection specifications (#829).
- The `--std` option now controls which VHDL standard the `--install`
  command uses to compile third-party libraries (#836).
- The prefix of an indexed or slice name now must be another name or
  function call, as required by the LRM (#835).
- The implementation of conversions in port maps has been reworked and
  fixes a number of long-standing issues (#843).
- Added support for `inertial` keyword in port maps (#843).
- Fixed a bug where `'last_value` could give the wrong result if the
  signal has multiple sources.
- Updated to OSVVM 2023.09a and UVVM 2023.09.16 for `nvc --install`.
- The `--exit-severity=` option now also controls which severity level
  results in a non-zero exit code (#850).
- Improvements to waveform dumping for signals with record types or
  types with non-locally-static bounds (#851, #852).
- The parameter for attributes with dimensions such as `'length(N)` may
  be any integer type when `--relaxed` is passed (#862).
- Resolved several other minor issues (#654, #854, #855, #859, #863).
- The default standard version was changed to VHDL-2008.
- The `--vhpi-trace` option now implies `--vhpi-debug`.
- The bounds of array aggregates are now calculated correctly in several
  corner cases (#873).
- Added supported for VHPI foreign subprograms.

## Version 1.11.3 - 2024-02-04
- Fixed incorrect effective value when a signal has multiple sources due
  to port-collapsing optimisation (#824).
- Signals that appear in aggregate choice expressions like `(S downto 0
  => '0')` are now included in the sensitivity list for concurrent
  statement equivalent processes, and in `process (all)` (#825).
- The direction of aggregates with range choices is now calculated
  correctly in VHDL-2008 mode (#826).
- Fixed a memory corruption bug when evaluating certain aggregates that
  contain a range association (#827).
- Resolved several other minor issues (#837, #839, #840).

## Version 1.11.2 - 2024-01-04
- Fixed an incorrect length check in the equivalent process for
  non-static port map actuals (#817).
- Library file names for design units that contain extended identifiers
  such as `/Foo/` are now encoded in a way that avoids illegal
  characters and case sensitivity issues on Windows and macOS (#816).
- Implemented `vhpiIsNullP` and `vhpiIsDiscreteP` for ranges.
- Fixed a crash when an aliased enumeration literal appears in a case
  choice expression (#819).
- Fixed calculation of longest static prefix with indexes and slices of
  a constant array (#820).
- Fixed a crash during elaboration when simplifying an if-statement that
  depends on a generate parameter (#821).
- Increased the limit on the number of subprogram arguments to allow
  compiling some Lattice IPs (from @sean-anderson-seco).

## Version 1.11.1 - 2023-12-16
- Fix crash during elaboration when an if-statement branch is always
  taken (#812).
- VHPI plugins can now access types in instantiated packages (from
  @sean-anderson-seco).
- The `--version` output now includes the bare Git commit SHA if the
  program is built from a shallow clone with no tags (#813).

## Version 1.11.0 - 2023-12-06
- New command `--cover-export` exports coverage data in the Cobertura
  XML format which is supported by most CI environments such as GitLab.
- Generics on internal instances can now be overridden with the `-g`
  elaboration option.  For example `-g uut.value=42`.
- Implemented the `'reflect` attribute and associated protected types
  from VHDL-2019.
- Added support for VHDL-2019 sequential block statements.
- Implemented the VHDL-2019 directory I/O functions in `std.env`.
- Added VHDL-2019 assert API (with @Blebowski).
- Implemented `'image`, `'value` and `to_string` for composite types in
  VHDL-2019.
- Implemented the "closely related record types" feature from VHDL-2019.
- Implemented the "composition with protected types" feature from
  VHDL-2019.
- The new `--shuffle` option runs processes in a random order which can
  help to identify code that depends on a particular execution order.
- Updated to OSVVM 2023.07 for `nvc --install`.
- Various enhancements and fixes to the VHPI implementation.
- Implemented the VHDL-2019 changes to `instance_name` and `path_name`
  for protected type variables.
- VHPI error messages are no longer reported as diagnostic messages on
  the console.  The new `--vhpi-debug` option restores the old
  behaviour.
- Support for type conversions between arrays with closely related
  element types.
- Added support for FSM state coverage collection (from @Blebowski).
- An alias of a type now correctly creates implicit aliases for each
  predefined operator of that type (#776).
- Improve overload resolution where a partial named association implies
  the formal parameter must be an array (#793).
- Handling of implicit conversion for universal types has been reworked
  to better comply with the LRM.
- Fixed a crash when string literal characters have a type which is an
  alias to another type (#801).
- Added a warning when calling the predefined `"="` and `"/="` operators
  on arrays and the left and right hand sides have different lengths.
- Expressions like `abs(x)**2.0` are now parsed correctly (#805).

## Version 1.10.4 - 2023-10-16
- Fixed compatibility with LLVM 17.
- Fixed an intermittent crash when using the `--jit` elaboration option.
- Improved overload resolution when subprogram argument is known to have
  character type.
- Improved bounds checking for port map actuals.
- Fixed a crash with aggregates for record types that contain an
  unconstrained field (#768).
- Fix spurious "checksum 00000000" error when analysing multiple design
  units and one contains `use work.all` (#769).
- Fix crash when using the `--relaxed` analysis option and multiple
  warnings are printed (#770).

## Version 1.10.3 - 2023-09-17
- Fixed memory corruption in rare circumstances with functions declared
  in process declarative regions (#751).
- Fixed a race condition when creating library directories that
  occasionally led to build failures with `make -j` (#746).
- Aliases of protected type methods are now allowed.
- Fixed a crash when a pragma appears outside of a design unit (#752).
- Fixed a crash analysing an alias of an alias of a subprogram (#755).
- Fixed an elaboration failure when an allocator expression has an
  array type with an unconstrained element (#756).
- Fixed a memory leak in the `--print-deps` command.
- Fixed a crash when evaluating globally static expressions during
  elaboration with coverage enabled (#759).
- Fixed an analysis crash where a predefined function for a type
  declared in a package is overridden in the package body only (#760).

## Version 1.10.2 - 2023-08-20
- Fixed a crash due to an array bounds check being incorrectly optimised
  out (#747).
- The type of string literals and aggregates in generic map associations
  such as `G => X"00"` where `G` has a generic type can now be
  determined correctly (#750).
- Fixed a spurious "duplicate declaration" error if a use clause for an
  instantiated packages appears in the same declarative region that
  instantiated the package (#750).
- Improved checking for configuration specifications.
- Empty bit string literals are now parsed correctly.
- Fixed stack corruption when a function returns an alias of one of its
  array arguments.

## Version 1.10.1 - 2023-07-28
- Fixed incorrect sensitivity list generation with concurrent statements
  such as `x <= C(y)` where C is a constant array.
- Fixed an incorrect optimisation which caused `'event` to return the
  wrong value in rare circumstances.
- Decimal bit string literals more than 64 bits wide are now supported
  (#731).
- The format of fractional `time` values returned by the standard
  `to_string` function was changed to match other simulators.
- Fixed a crash when constant folding a locally static expression in a
  package body (#742).
- Added support for reading command line arguments in VHPI (from
  @Forty-Bot).
- Fixed a compilation error when using the predefined
  `minimum`/`maximum` functions with arrays of physical types.
- Overloaded protected procedure calls could read the wrong value of
  protected type variables in rare circumstances.

## Version 1.10.0 - 2023-07-14
- The Zstandard compression library is now a build dependency.  Install
  `libzstd-dev` or similar.
- The `integer` type is now 64-bit in VHDL-2019 mode.
- The [VUnit](https://vunit.github.io/) VHDL libraries can now be
  installed with `nvc --install vunit` but please note this does not
  install the Python infrastructure.
- Updated to OSVVM 2023.05 and UVVM 2023.03.21 for `nvc --install`.
- Conditional expressions are now allowed in constant, signal, and
  variable declarations in VHDL-2019 mode.
- Conditional return statements are now supported in VHDL-2019.
- Added support for the "function knows vector size" feature in
  VHDL-2019.
- Entity ports with variable class and protected type are now supported
  in VHDL-2019 mode.
- The [xpm_vhdl](https://github.com/fransschreuder/xpm_vhdl) project
  which provides VHDL models of the Xilinx XPM macros can now be
  installed with `nvc --install xpm_vhdl`.
- Many improvements to the VHPI implementation (from @Forty-Bot).
- `vhpi_put_value` with `vhpiDepositPropagate` mode is now supported.
- The Synopsys `std_logic_misc` package is now compiled for 2008 (#696).
- Fixed an issue where leading `NUL` characters in a report message
  would prevent the entire message being printed (#700).
- Added support for interfaces in VHDL-2019 including mode view
  declarations, mode view indications, and the `'converse` attribute.
- Added support for VHDL-2008 matching `select?` statements (#705).
- Added support for the new `'designated_subtype` and `'index`
  attributes in VHDL-2019.
- Implemented the date/time functions from `std.env` in VHDL-2019.
- The default exit severity was changed from `error` to `failure`.  This
  means a failing assertion no longer immediately terminates the
  simulation.  The old behaviour can be restored with
  `--exit-severity=error`.
- Comparison operators as well as `minimum`/`maximum` functions are now
  defined for all scalar array types in VHDL-2019.
- Added support for selected signal and variable sequential assignment
  statements.
- The `-a` analysis command now accepts an `-f list` option where `list`
  is a text file containing a list of files to analyse.  Alternatively
  this may be written `@list`.
- Accesses to protected types and files are now allowed in VHDL-2019.
- Fixed a crash when indexing a null array (#734).
- Named and range choices are now supported in aggregate targets of
  variable and signal assignments (#712).
- The `synopsys.attributes` package is no longer distributed or built as
  part of the standard libraries.

## Version 1.9.2 - 2023-05-01
- Fix elaboration errors with recursive entity instantiation (#668).
- Updated to latest GtkWave FST writer library.
- Fix crash when an external name is used in a wait expression (#674).
- Fix stack corruption when passing large numbers of arguments (#665).
- Protected procedure calls with `out` or `inout` signal arguments now
  create drivers (#675).
- Fixed a crash when a `next` or `exit` statement appears inside
  `process (all)` (#676).
- The `--jit` elaboration options now works on Intel Macs (#680).
- Fixed a corner case where a forced signal with no drivers had the
  wrong effective value after `release` (#681).
- Fixed a crash when a signal assignment statement contains only
  `unaffected` (#677).

## Version 1.9.1 - 2023-04-15
- Fix build errors and warnings on MSYS2 Clang x64 environment.
- Fix build failure due to missing `SHT_X86_64_UNWIND` on Alpine and
  Ubuntu 18.04 (#666).
- Elaboration now works correctly when the `--with-system-cc=` configure
  argument is given a non-absolute path (#667).
- Fixed a crash when a subprogram declared in a for-generate block is
  called during elaboration (#668).
- Real to physical or 64-bit integer conversion now produces the correct
  result when evaluated during elaboration (#669).
- Matching `case?` statements are now handled correctly in inside
  `process (all)` (#670).
- Pass `-no_fixup_chains` to linker on macOS to avoid warning.
- `;` can now be used as a separator in the `--work` and `--map`
  arguments on Windows in addition to `:` (#671).

## Version 1.9.0 - 2023-04-07
- Code generation has been rewritten to enable faster elaboration and
  "just-in-time" compilation in the future.
- Now compatible with LLVM 16.
- Implemented the VHDL-2019 call path reporting API.
- The `elsif` VHDL-2019 conditional analysis directive now works
  correctly (#604).
- The `'transaction` implicit signal no longer incurs a delta-cycle
  delay.
- `x'ascending` now reports the correct result if `x` has unconstrained
  array type and null range.
- The predefined `"="` operator on record types now always uses the
  predefined equality comparison for fields even in the presence of a
  user-defined `"="` operator.
- It is no longer necessary on Windows to link VHPI plugins at
  elaboration time with `NVC_FOREIGN_OBJ`.  Use the `--load` option to
  load the plugin at run time as on other operating systems.
- The experimental `--jit` elaboration option defers native code
  generation until run time.  This can dramatically reduce total test
  time for short-running simulations.
- Statements like `wait for X` where `X` is negative but not a constant
  now produce an error at run time (#633).
- NVC is now supported by [VUnit](https://vunit.github.io/).
- Implicit signal attributes like `'transaction` are now considered
  static signal names (#640).
- Added support for fine-grained coverage collection via
  `--coverage-spec` elaboration option (from @Blebowski).
- The ABI for passing unconstrained arrays to foreign subprograms
  changed slightly, see the manual for details.
- Implemented new file I/O operations from VHDL-2019.
- Added analysis option `--define` to set user-defined conditional
  analysis identifiers (from @Blebowski).
- Optional support for using ZSTD to compress library files if
  `libzstd-dev` is installed.
- ISO-8859-1 extended characters are now handled properly in identifiers
  and when printing to the terminal.
- The new `configure` option `--disable-default-paths` disables the
  default library search paths (#652).
- Subtype indications used as case range choices no longer crash during
  analysis (#655).
- The default standard version was changed to VHDL-2002 and will likely
  change again to -2008 in a future release.  Users are recommended to
  use the `--std=` option to specify an explicit standard revision to
  avoid any compatibility issues.
- Fixed a crash when elaborating a port map which contains a subtype of
  a record (#662).
- Implemented VHDL-2019 syntax relaxations for empty records and
  trailing semicolon in interface lists (from @bpadalino).
- A Bash auto-completion script is now installed by default.  Run
  `configure` with `--without-bash-completion` to disable this.

## Version 1.8.2 - 2023-02-14
- Fixed "failed to suspend thread" crash on macOS.
- Fix incorrect coverage scope nesting with array case statements (from
  @Blebowski).
- Expressions like `FOO(X)'DELAYED` now work as expected rather than
  producing a fatal error (#603).
- Fixed a bug where data was not propagated through inout ports in
  certain conditions (#609).
- The `-gNAME=VALUE` option to set generic values from the command line
  now works correctly for subtypes of enumeration types (#618).
- Fixed crash when creating an array of record subtypes where the
  subtype declaration has an element constraint (#615).

## Version 1.8.1 - 2023-01-23
- Initial signal values for certain types were not dumped correctly in
  FST files on Windows (#596).
- Missing `thirdparty/str-two-way.h` from distribution tarball (#599).

## Version 1.8.0 - 2023-01-22
- The `--disable-opt` and `--native` elaborate options which were
  deprecated in version 1.3 have been removed.
- The JSON dumper which was unmaintained for several years has been
  removed.
- VHDL-2019 mode can be enabled with `--std=2019`.  Please note there is
  very limited support for this standard at present.
- The new `--no-save` elaboration option skips saving the elaborated
  design and other generated files to the working library.
- Added support for `else` and `elsif` in generate statements (#510).
- Xilinx Vivado vendor libraries can now be compiled with `nvc --install
  vivado`.
- LLVM 8.0 or later is now required due to deprecation of non-opaque
  pointers.
- Altera/Intel Quartus vendor libraries can now be compiled with `nvc
  --install quartus`.
- The `nvc --version` output now includes the commit hash if built from
  a Git checkout.
- The new `--gtkw` run option writes a `.gtkw` save file for GtkWave
  containing all the signals in the design (suggested by @amb5l).
- `libffi` is now a build-time dependency.
- Negation of the smallest negative value of a type such as
  `-integer'left` now produces an error.
- Default OSVVM version updated to 2022.11.
- `case .. generate` statements are now supported in VHDL-2008.
- Coverage implementation was reworked and now collects statement,
  branch, expression and toggle metrics (from @Blebowski).
- The `--make` command is deprecated and will be repurposed in a later
  release.  Use the new `--print-deps` command instead to generate
  Makefile dependencies.

## Version 1.7.2 - 2022-10-16
- Fixed build on FreeBSD/arm (#534).
- Fixed crash with generic package instantiation (#520).
- Now compatible with LLVM 15.0.
- Fixed calculation of longest static prefix with `'RANGE` expression
  (#542).
- `MOD` and `REM` are now defined for physical types in VHDL-2008
  (#540).
- Signal declarations are now allowed in entity declarative part (#547).
- Protected objects are now allowed in concurrent procedure calls
  (#547).
- Opening a file with `APPEND_MODE` now actually appends to the file
  instead of truncating (#551).

## Version 1.7.1 - 2022-08-31
- Added missing textio `WRITE [LINE, REAL, STRING]` in VHDL-2008.
- Added support for FreeBSD/powerpc (#503, #504, from @pkubaj).
- Fixed "missing vcode unit" error during elaboration (#502).
- Fixed crash with recursive entity instantiation (#502).
- Fixed error with expressions like `X'ELEMENT'LENGTH` (#508).
- Added support for FreeBSD/i386.
- Fixed crash reading resolved value of record signal (#502).
- Improved folding of for-generate expressions (#514).
- Fixed memory leak when forcing signals.
- Fixed crash with type conversion in generic map (#518).
- Fixed crash with expressions like `X'DELAYED'STABLE` (#517).
- External names now work with record signals (#520).
- Xilinx Vivado vendor libraries can now be compiled with `nvc --install
  vivado`.
- VITAL libraries are now built by default on Windows.
- Fixed build with old versions of Glibc.
- Resolution functions with nested record types now behave correctly
  (#516).
- Avoid repeated `stat(2)` calls when accessing library.
- Fixed very slow elaboration in some cases with function calls in
  generic map expressions.
- Fixed intermittent segfault during elaboration (#506).
- Fixed incorrect constant folding of case statements with range
  choices.
- Fixed crash with constrained array declared in entity.
- Real valued signals can now be dumped in FST files (#524).
- Fixed signal assignment delay with side effects being evaluated twice
  (#527).
- An error is now reported for duplicate choices in array-type case
  statements (#528).

## Version 1.7.0 - 2022-08-07
- *Breaking change:* In-tree builds are no longer supported: use a
  separate build directory instead.
- *Breaking change:* The `--force-init` command is deprecated and has no
  effect.
- Added support for VHDL-2008 type generics on packages and entities.
- Diagnostic messages have been enhanced with more contextual
  information.
- Added support for record element constraints and record fields with
  unconstrained array types.
- Alias of multidimensional array allowed in VHDL-2008 mode.
- Implemented VHDL-2008 rules for aggregates with slices.
- VHPI is now always enabled at build time and the `--enable-vhpi`
  configure option has no effect.
- Arithmetic operations that overflow the underlying machine type now
  produce an error (#101).
- Added support for VHDL-2008 force/release assignments.
- Basic support for external names in VHDL-2008.
- Matching case `case?` statements are supported in VHDL-2008 mode.
- Fixed several bugs in the implementation of guarded signals.
- Implemented VHDL-2008 rules for generic visibility.
- Shared variable declaration permitted in entity declaration.
- Case expression no longer requires a locally static subtype in
  VHDL-2008 mode (#460).
- The VHDL heap is now garbage collected as required by VHDL-2019 and
  the `deallocate` operator has no effect other than setting the access
  to `null`.
- A new global option `-H` specifies the size of the simulation heap and
  defaults to 16 megabytes.
- Concurrent procedure call allowed in entity statement part.
- Added support for `'SUBTYPE` and `'ELEMENT` attributes in VHDL-2008.
- The new top-level `--init` command creates a new empty library
  directory.
- The `-a` analysis command now reads from the standard input if the
  file name is `-`.
- Added support for array element constraints in VHDL-2008.
- The `--prefer-explicit` analysis option which was deprecated before
  the 1.0 release has been removed.
- A new `--relaxed` analysis option enables "relaxed rules" mode.  This
  has the same effect as enabling all the existing `--relax=` options.
  However some constructs will still produce warnings.
- The `--relax=` analysis option is deprecated and is now equivalent to
  passing `--relaxed`.  The individual options are ignored.
- Added support for generic subprograms in VHDL-2008.
- New command `--install` allows easy installation of common third-party
  packages such as OSVVM and UVVM.
- Identifiers in waveform dumps are now in lower case instead of upper
  case.
- The function `CURRENT_DELTA_CYCLE` in `NVC.SIM_PKG` can be used to
  query the current delta cycle number.

## Version 1.6.2 - 2022-04-03
- Fix `make -j` with GNU make (#440).
- Subtraction from zero could return the wrong result in some
  circumstances.
- Fix incorrect code generation for access-to-array.
- Fix assertion failure with nested context.
- Generic declarations are now allowed to hide the entity name.
- Fix spurious error about duplicate declarations when using VHDL-2008
  context declarations.
- Fix incorrect default generic value when component and entity specify
  generics in different order (#448).
- Postponed processes with sensitivity lists now work correctly.
- Unit tests no longer fail when built without debug symbols (#445).
- Simulation now correctly terminates when time reaches `TIME'HIGH`.
- Assertion failure and report messages were not printed during the
  initialisation phase of the simulation.

## Version 1.6.1 - 2022-02-05
- Fix compatibility with BSD make (#440).
- Fix an out-of-memory condition when initialising processes (#441).
- Fix incorrect generic value in binding specification (#442).
- Fix spurious error in overload resolution if required arguments follow
  optional arguments (#443).
- Fix intermittent crash generating code for enumerated types (#444).
- Minor elaboration performance optimisation.

## Version 1.6.0 - 2022-01-25
- Name resolution and overload resolution has been completely rewritten
  which should fix a number of long-standing issues.
- The elaboration phase was largely written which fixes a number of
  long-standing issues and significantly improves elaboration speed.
- VHDL-2008 IEEE standard libraries are now built and installed in
  addition to the VHDL-1993 libraries.
- The VHDL-1993 standard libraries are now derived from the Apache 2.0
  licensed sources from VHDL-2019.
- There is now a project website at
  [https://www.nickg.me.uk/nvc/](https://www.nickg.me.uk/nvc/). Please
  link to this in preference to the GitHub project page.
- Compiled VHDL code now includes DWARF debug information which is used
  for runtime stack trace if libdw or libdwarf is installed.
- Added support for VHDL-2008 reduction operators, match operators, and
  condition conversion.
- Added support for VHDL-2008 element resolution.
- Variable assignment now supports aggregate targets.
- The `--relax=impure` option allows pure functions to call impure
  functions.
- Added support for VHDL-2008 "all" sensitised processes.
- Added support for ports and generics in block statements.
- Added support for the 'BASE attribute.
- Type name now allowed in element association choice (#407).
- Implement textio READ procedure for REAL.
- LLVM 6.0 or later is now required to build.
- Added support for MINIMUM, MAXIMUM, and TO_STRING predefined operators
  in VHDL-2008.
- VCD files are now generated from FST data in a similar manner to
  `fst2vcd(1)`. This should improve compatibility with other tools.
- Added support for 'LAST_ACTIVE attribute (#423).
- Added support for 'DRIVING and 'DRIVING_VALUE attributes.
- Added a new option `--ieee-warnings=off` to disable warning messages
  from the standard IEEE packages.
- Support for configurations has been significantly improved (#372).
- Added support for VHDL-2008 delimited comments.
- Added support for guard expressions on blocks.
- Added support for guarded signals.
- Added support for HREAD, HWRITE, and other TEXTIO additions in
  VHDL-2008.
- Code generation now happens in parallel when LLVM is built with
  multi-threading enabled.
- Link time optimisation (LTO) is now enabled for release builds where
  supported.
- The default assertion failure message for certain simple scalar
  comparisons now shows the values of the left and right hand sides.
- Added support for VHDL-2008 conditional variable assignment
  statements.
- Added support for VHDL-2008 extended bit string literals.
- Non-globally-static actuals allowed in port maps in VHDL-2008 mode.
- Added support for VHDL-2008 sequential conditional signal assignment
  statements.
- Added basic support for package generics and package instantiation.
- Nested arrays can now be included in the waveform dump but only if the
  `--dump-arrays` option is passed. This is disabled my default due the
  significant performance and memory overhead.
- Added support for record types in waveform dump (#216).
- Added support for foreign subprograms using the VHPIDIRECT protocol.
- Library build is now reproducible when running `make -j`.
- Fix a constant folding crash with nested records.
- Fixed a crash when a record aggregate contains an "others" association
  and the fields have array types with different lengths.
- Fixed a stack overflow when a subprogram with unconstrained array
  arguments is called repeatedly in a loop (#414).
- Fixed intermittent crash when evaluating nested constant records
  (#425).
- Fixed missing import libraries on Windows (#424).
- Standard libraries are now installed under `$prefix/lib/nvc/` instead
  of `$prefix/share/nvc`.
- New configure option `--disable-vital` disables building the VITAL
  packages whose license status is unclear.
- Support for the LXT wave output format, which was deprecated in
  version 1.5, has been removed. Use the default FST format instead.
- The `fetch-ieee.sh` script which did nothing since the last release
  has been removed.
- The `--codegen` command, which has been deprecated since 1.3, was
  removed.
- The `--profile` option now prints internal simulation statistics
  instead of the top processes by CPU time.

## Version 1.5.3 - 2021-11-13
- Handle access(2) returning EPERM in macOS sandbox (#421).
- Fix race when multiple processes concurrently update a library.
- Fix `--syntax` command when file contains multiple design units.
- Allow constant folding of nand/nor/xor/xnor.
- Fix potential out of memory condition when evaluating complex assert
  expressions.
- Fix incorrect result of `mod` operator with negative operands.
- Fixed intermittent crash when evaluating nested constant records
  (#425).
- Buffer too small for printing TIME'HIGH (#98).

## Version 1.5.2 - 2021-07-28
- Link libexecinfo on FreeBSD.
- Implement textio READ procedure for BIT and TIME (#408).
- Fixed a crash when a long running procedure suspends in a loop (#412).
- Fix static linking with LLVM 12.0.
- Fix crash when assigning to a signal declared in a package.
- Fix incorrect recording of dependencies which caused a failure to load
  generated DLLs on Windows.
- Fix file locking error when a library is located on NFS (#417).
- Optimise loading large library index from disk.
- Fix a crash when using 'VALUE with enumeration subtypes (#419).
- Fix a crash when a signal with more than 256 elements is declared in a
  package (#420).

## Version 1.5.1 - 2021-04-09
- Fix a compiler warning in vcode.c.
- Disable VHDL backtrace on non-Linux systems as the symbol names cannot
  be parsed reliably (#385).
- Update to latest `pc_from_uncontext.m4` for Apple M1 support.
- Fix incorrect application of LRM rules for building an equivalent wait
  statement for concurrent statements.
- Library build is now reproducible when running `make -j` (#409).
- Fix assertion failure with nested record type (#404).
- Use Pandoc to generate the manual page.

## Version 1.5 - 2020-07-19
- IEEE library sources are now distributed
- Updated FST library to match GtkWave 3.3.79
- The LXT wave output format is deprecated, use FST instead
- Fix incorrect file name in assertion message
- Fix crash while recovering from parse error
- Add `--dump-json` command to print AST as JSON (from Sebastien Van
  Cauwenberghe)
- Fix crash when using LLVM 7 and later
- Fix spurious assertion failure in `std.textio.readline`
- Reals are now rounded to the nearest integer as specified by the LRM
- Fix crash when constant folding uses too much memory
- Improved memory management in evaluator (thanks to Frank Mori Hess)
- Various other minor fixes and improvements

## Version 1.4 - 2018-07-16
- Windows with MSYS2 is now fully supported
- Continuous integration for OS X and Windows using Travis and AppVeyor
- Record resolution functions are now supported
- The `--relax=prefer-explicit` option now works correctly

## Version 1.3 - 2017-12-31
- Native code is always generated on platforms that support it
- Initial support for VHDL-2017 conditional compilation blocks
- The TCL shell has been removed
- Various code generation and constant folding fixes
- Fix crash when build IEEE library from non-clean tree
- ORC is used for JIT if LLVM version is 3.9 or later
- LLVM 3.8 or later is now required
- Added `-O0` to `-O3` options to control LLVM optimisation level
- The `--disable-opt` option is deprecated, use `-O0` instead
- The elaborate `--native` option is now a global option and should
  be placed before the `-e` command
- The `--codegen` command is deprecated, use `--native` when analysing
  to generate native shared libraries for packages

## Version 1.2 - 2017-05-04
- Compile time evaluation now uses vcode
- Record aggregates can now be constant folded (#305)
- The TCL shell is deprecated and will be removed in the next release
- Compatible with LLVM 4.0
- Functions returning records can now be constant folded (#315)
- LLVM 3.4 or later is now required

## Version 1.1 - 2016-11-05
- Improvements to based literal parsing
- Improved stack traces on Linux when `libdw-dev` installed
- Fixed elaboration of subprograms in entity declarations
- Improved elaboration performance when design contains many signals
- Fixed various bugs involving record signals
- Fixed sensitivity list generation for concurrent procedure calls
- Improvements to simulation performance
- Implemented `vhpi_get_phys`
- Added command `--list` to print all units in a library
- Rewrote the `run_regr` program in C so `make check` no longer requires Ruby
- The `--relax=generic-static` option is now renamed to `--relax=locally-static` and
  applies in wider range of contexts

## Version 1.0 - 2016-05-01
- First stable release
