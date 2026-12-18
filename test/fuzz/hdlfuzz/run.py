#
#  Copyright (C) 2026  Christos Gentsos
#
#  This program is free software: you can redistribute it and/or modify
#  it under the terms of the GNU General Public License as published by
#  the Free Software Foundation, either version 3 of the License, or
#  (at your option) any later version.
#
#  This program is distributed in the hope that it will be useful,
#  but WITHOUT ANY WARRANTY; without even the implied warranty of
#  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#  GNU General Public License for more details.
#
#  You should have received a copy of the GNU General Public License
#  along with this program.  If not, see <http://www.gnu.org/licenses/>.
#


"""Run configurations and tool drivers.

One Config describes one way of running a case (a nvc island mode, GHDL).  A
RunResult is what a config produced: outcome class (level L0), merged text
output and the waveform file.  Nothing here compares results.

Resource rules (plan section 7): every tool call has a hard timeout and runs
in its own process group (killed by pid, never by name); core dumps off;
the JIT cache is private per nvc binary and per worker, because the shared
cache is keyed on the git SHA only.
"""

import hashlib
import os
import re
import resource
import shutil
import signal
import subprocess
import time
import zlib
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

TOOL_TIMEOUT = 60          # seconds, per tool call (hard ceiling 300)
STOP_DELTA = 1000

# same pattern as the external-suite harness (crash = signal, internal error,
# sanitizer text)
CRASH_RE = re.compile(
    r'internal error|Caught signal|\*\*\* Caught|AddressSanitizer|SIGSEGV|'
    r'SEGV on|nvc[^\n]*Assertion .* failed|LeakSanitizer|'
    r'UndefinedBehaviorSanitizer|runtime error:|Stack dump|abort\(\)|'
    r'Aborted|core dumped|fatal_trace', re.I)
UNSUPPORTED_RE = re.compile(r'\bsorry\b|not (?:yet )?(?:supported|implemented)',
                            re.I)
DELTA_LIMIT_RE = re.compile(r'iteration limit|limit of \d+ delta cycles|'
                            r'delta cycle limit|too many delta', re.I)
ERROR_RE = re.compile(r'^\*\* (?:Error|Fatal): ', re.M)
FAILURE_RE = re.compile(r'^\*\* (?:Failure|Fatal): ', re.M)

OUTCOMES = ("ok", "failure", "reject", "unsupported", "crash", "timeout",
            "deltalimit", "incomplete")


def finished(case, outcome, text):
    """A clean exit counts as ok only if the end marker report is there."""
    if outcome == "ok" and case.end_marker and case.end_marker not in text:
        return "incomplete"
    return outcome


@dataclass(frozen=True)
class Config:
    name: str
    tool: str = "nvc"                     # "nvc" | "ghdl" | "icarus" | "verilator"
    elab_args: Tuple[str, ...] = ()
    elab_env: Tuple[Tuple[str, str], ...] = ()
    run_args: Tuple[str, ...] = ()
    run_env: Tuple[Tuple[str, str], ...] = ()
    waves: bool = True
    needs: Tuple[str, ...] = ()           # capabilities the build must have
    probe: bool = False                   # run with the late-observer plug-in
    byname: bool = False                  # probe resolves signals by name late
    # access setting (--access / --access-file) of the run: "", "auto",
    # "full" or "file"; "{access_file}" in run_args is the case's file
    access: str = ""
    # runs the SV engine (--sv-engine=fast): run with NVC_SVSIM_STRICT=1 and
    # NVC_SVSIM_STATS=1 so that a design-wide fallback to the RTL islands is
    # an error and the result records whether svsim took the DUT
    svsim: bool = False
    # the run must prove it ran the core engine: NVC_SV_CORE_STATS prints
    # "SVCORE-RT: regions=N" (see parse_core_stats)
    core: bool = False
    # tiers S1D/S1E/S1C (gen_sdf): elaborate with the SDF file of the case
    # (--sdf, --delay), the baked design (the SDF values written into
    # per-instance cell copies, no SDF), or only dump the annotation
    # records (compared with the gold records of the case)
    sdf: bool = False
    baked: bool = False
    records: bool = False

    def elab_key(self):
        return (self.tool, self.elab_args, self.elab_env, self.sdf,
                self.baked)


# plan section 5.2 (C2 subset); C7 adds the rest
_SPEC = (("NVC_ISLAND_SPEC", "1"),)
CONFIGS: Dict[str, Config] = {c.name: c for c in (
    Config("ref", elab_args=("--rtl-islands=off",), needs=("rtl_islands",)),
    Config("default"),
    Config("islands", elab_args=("--sv-engine=islands",), needs=("sv_engine",)),
    # Speculative 2-state islands are on by default: nospec turns them off
    Config("nospec", elab_env=(("NVC_ISLAND_SPEC", "0"),)),
    Config("nofast", run_args=("--no-island-fast",),
           needs=("no_island_fast",)),
    # Fuzz runs are short: promote from the start (NVC_ISLAND_SPEC_START)
    Config("spec", elab_env=_SPEC,
           run_env=(("NVC_ISLAND_SPEC_START", "0"),)),
    Config("specA", elab_env=_SPEC,
           run_env=(("NVC_ISLAND_SPEC_FORCE", "A"),)),
    Config("ghdl", tool="ghdl"),
    # Deopt stress of speculative islands: promotion check every delta and
    # a deopt of every Mode A island each 2 deltas
    Config("stress", run_env=(("NVC_ISLAND_SPEC_STRESS", "2"),
                              ("NVC_ISLAND_SPEC_START", "0"))),
    # SV engine: skipped with a note while the build lacks the option; the
    # env variants switch off parts of it.  The run must prove it ran svsim
    # (see Config.svsim).  "svsim" runs without a waveform (a dump makes
    # every net published, which hides bugs of the nets svsim keeps to
    # itself); "svsim_w" with one, compared per time step with "ref".
    Config("svsim", elab_args=("--sv-engine=fast",), waves=False,
           needs=("sv_engine",), svsim=True),
    Config("svsim_w", elab_args=("--sv-engine=fast",),
           needs=("sv_engine", "svsim_wave"), svsim=True),
    Config("svsim_arm0", elab_args=("--sv-engine=fast",), waves=False,
           run_env=(("NVC_SVSIM_ARM", "0"),), needs=("sv_engine",),
           svsim=True),
    Config("svsim_2s0", elab_args=("--sv-engine=fast",), waves=False,
           run_env=(("NVC_SVSIM_2S", "0"),), needs=("sv_engine",),
           svsim=True),
    # 2-state cone variants, off by default (svsim-lower.c)
    Config("svsim_2s1", elab_args=("--sv-engine=fast",), waves=False,
           run_env=(("NVC_SVSIM_2S", "1"),), needs=("sv_engine",),
           svsim=True),
    # Flat word-level SV core engine (--sv-engine=core), without waves
    Config("core", elab_args=("--sv-engine=core",), waves=False,
           needs=("sv_engine",)),
    # ... and with a waveform, compared per time step with "ref" (the run
    # must prove it ran the core engine: Config.core)
    Config("core_w", elab_args=("--sv-engine=core",), needs=("sv_engine",),
           core=True),
    Config("core4s", elab_args=("--sv-engine=core",), waves=False,
           run_env=(("NVC_SV_CORE_4S", "1"),), needs=("sv_engine",)),
    # --2state: the whole design 2-state (--2state=all) in the reference,
    # the islands and svsim, and the RTL islands' --2state against svsim's.
    # The 2-state results differ from those of "ref": campaigns of these
    # compare against "ref2s" or "isl2s" (HDLFUZZ_REF)
    Config("ref2s", elab_args=("--rtl-islands=off", "--2state=all"),
           needs=("rtl_islands",)),
    Config("default2s", elab_args=("--2state=all",)),
    Config("svsim2s", elab_args=("--sv-engine=fast", "--2state=all"),
           waves=False, needs=("sv_engine",), svsim=True),
    Config("core2s", elab_args=("--sv-engine=core", "--2state=all"),
           waves=False, needs=("sv_engine",)),
    Config("isl2s", elab_args=("--2state",)),
    Config("svsimisl2s", elab_args=("--sv-engine=fast", "--2state"),
           waves=False, needs=("sv_engine",), svsim=True),
    # --2state=islands in the kernel alone, the reference of "isl2s" and
    # "svsimisl2s" (HDLFUZZ_REF)
    Config("refisl2s", elab_args=("--rtl-islands=off", "--2state"),
           needs=("rtl_islands",)),
    # --2state=all without the time-0 run of level-sensitive always blocks
    # (--no-2state-time0, the default of the "2s" configurations); compare
    # against "ref2sn" (HDLFUZZ_REF)
    Config("ref2sn", elab_args=("--rtl-islands=off", "--2state=all",
                                "--no-2state-time0"),
           needs=("rtl_islands", "two_state_time0")),
    Config("default2sn", elab_args=("--2state=all", "--no-2state-time0"),
           needs=("two_state_time0",)),
    Config("svsim2sn", elab_args=("--sv-engine=fast", "--2state=all",
                                  "--no-2state-time0"),
           waves=False, needs=("sv_engine", "two_state_time0"), svsim=True),
    # SDF tiers: sdf_* annotate the netlist with the SDF file of the case
    # (sdf_ref = islands off is their reference), bk_* run the baked design
    # (bk_ref = islands off is the baked oracle, compared with sdf_ref; the
    # other bk_* only with bk_ref, HDLFUZZ_REF=bk_ref), sdf_records checks
    # the annotation records against the gold records
    Config("sdf_ref", elab_args=("--rtl-islands=off",), sdf=True,
           needs=("rtl_islands", "sdf_records")),
    Config("sdf_default", sdf=True, needs=("sdf_records",)),
    Config("sdf_svsim", elab_args=("--sv-engine=fast",), waves=False,
           sdf=True, needs=("sv_engine", "sdf_records"), svsim=True),
    Config("bk_ref", elab_args=("--rtl-islands=off",), baked=True,
           needs=("rtl_islands",)),
    Config("bk_default", baked=True),
    Config("bk_svsim", elab_args=("--sv-engine=fast",), waves=False,
           baked=True, needs=("sv_engine",), svsim=True),
    # the hosted path and net stages off (NVC_SVSIM_STAGE=0, svsim only; a
    # build without the switch runs as sdf_svsim)
    Config("sdf_hostoff", elab_args=("--sv-engine=fast",), waves=False,
           sdf=True, run_env=(("NVC_SVSIM_STAGE", "0"),),
           needs=("sv_engine", "sdf_records"), svsim=True),
    Config("bk_hostoff", elab_args=("--sv-engine=fast",), waves=False,
           baked=True, run_env=(("NVC_SVSIM_STAGE", "0"),),
           needs=("sv_engine",), svsim=True),
    Config("sdf_records", sdf=True, records=True, waves=False,
           needs=("sdf_records",)),
    Config("icarus", tool="icarus"),
    Config("verilator", tool="verilator", waves=False),
    # The late-observer probe (test/vpi/vpi_probe.c, test/vhpi/vhpi_probe.c):
    # the same island modes with a plug-in that reads, puts and attaches
    # value-change callbacks at times taken from a per-case seed.  Waves are
    # off (a wave dump makes every signal published, which is what the probe
    # tests are about); each probe configuration is compared with "pref".
    Config("pref", elab_args=("--rtl-islands=off",), waves=False,
           needs=("rtl_islands", "probe"), probe=True),
    Config("pdefault", waves=False, needs=("probe",), probe=True),
    Config("pnospec", elab_env=(("NVC_ISLAND_SPEC", "0"),), waves=False,
           needs=("probe",), probe=True),
    Config("pnofast", run_args=("--no-island-fast",), waves=False,
           needs=("no_island_fast", "probe"), probe=True),
    Config("psvsim", elab_args=("--sv-engine=fast",), waves=False,
           needs=("sv_engine", "svsim_wave", "probe"), probe=True,
           svsim=True),
    # Reduced visibility (--access, --access-file; skipped with a note while
    # the build lacks them).  "full" is today's behaviour, "auto" the
    # reduced default, "file" adds the random access file of the case.  The
    # access option goes on the run step; svsim_* also select the fast SV
    # engine at elaboration.  Results must equal "ref" whatever the setting.
    Config("acc_auto", run_args=("--access=auto",), needs=("access",),
           access="auto"),
    Config("acc_full", run_args=("--access=full",), needs=("access",),
           access="full"),
    Config("acc_file", run_args=("--access-file={access_file}",),
           needs=("access_file",), access="file"),
    Config("svsim_auto", elab_args=("--sv-engine=fast",),
           run_args=("--access=auto",), waves=False,
           needs=("sv_engine", "access"), access="auto", svsim=True),
    Config("svsim_full", elab_args=("--sv-engine=fast",),
           run_args=("--access=full",), waves=False,
           needs=("sv_engine", "access"), access="full", svsim=True),
    Config("svsim_file", elab_args=("--sv-engine=fast",),
           run_args=("--access-file={access_file}",), waves=False,
           needs=("sv_engine", "access_file"), access="file", svsim=True),
    # Late requests by name under every access setting.  The reference is
    # "paref" (islands off, no access option); a signal the simulator reports
    # as not visible is accepted, a different value is not.  The pasv*
    # variants run the fast SV engine (with a plug-in since V4).
    Config("paref", elab_args=("--rtl-islands=off",), waves=False,
           needs=("rtl_islands", "probe"), probe=True, byname=True),
    Config("padefault", waves=False, needs=("probe",), probe=True,
           byname=True),
    Config("paauto", run_args=("--access=auto",), waves=False,
           needs=("probe", "access"), probe=True, byname=True,
           access="auto"),
    Config("pafull", run_args=("--access=full",), waves=False,
           needs=("probe", "access"), probe=True, byname=True,
           access="full"),
    Config("pafile", run_args=("--access-file={access_file}",), waves=False,
           needs=("probe", "access_file"), probe=True, byname=True,
           access="file"),
    Config("pasvauto", elab_args=("--sv-engine=fast",),
           run_args=("--access=auto",), waves=False,
           needs=("sv_engine", "svsim_wave", "probe", "access"), probe=True,
           byname=True, access="auto", svsim=True),
    Config("pasvfull", elab_args=("--sv-engine=fast",),
           run_args=("--access=full",), waves=False,
           needs=("sv_engine", "svsim_wave", "probe", "access"), probe=True,
           byname=True, access="full", svsim=True),
    Config("pasvfile", elab_args=("--sv-engine=fast",),
           run_args=("--access-file={access_file}",), waves=False,
           needs=("sv_engine", "svsim_wave", "probe", "access_file"),
           probe=True, byname=True, access="file", svsim=True),
)}
DEFAULT_CONFIGS = ("ref", "default", "nospec", "nofast", "spec", "specA",
                   "ghdl")
# tier S1 (SystemVerilog)
DEFAULT_CONFIGS_SV = ("ref", "default", "nospec", "nofast", "specA", "stress",
                      "icarus", "verilator")


def default_configs(lang):
    return DEFAULT_CONFIGS_SV if lang == "sv" else DEFAULT_CONFIGS
PROBE_REF = "pref"
PROBE_CONFIGS = ("pref", "pdefault", "pnospec", "pnofast")
# the probe and the late requests by name under the fast SV engine (SV cases)
PROBE_SVSIM_CONFIGS = ("pref", "psvsim")
# reduced visibility groups: "vis" (results equal to ref) and "pvis" (late
# requests by name: a value equal to the reference's, or "not visible")
VIS_CONFIGS = ("acc_auto", "acc_full", "acc_file", "svsim_auto", "svsim_full",
               "svsim_file")
PROBE_ACCESS_REF = "paref"
PROBE_ACCESS_CONFIGS = ("paref", "padefault", "paauto", "pafull", "pafile")
PROBE_ACCESS_SVSIM_CONFIGS = ("paref", "pasvauto", "pasvfull", "pasvfile")
GROUPS = {"probe": PROBE_CONFIGS, "vis": VIS_CONFIGS,
          "pvis": PROBE_ACCESS_CONFIGS, "psv": PROBE_SVSIM_CONFIGS,
          "pasv": PROBE_ACCESS_SVSIM_CONFIGS}


def expand_configs(names):
    """Configuration names with the group names "probe", "vis" and "pvis"
    replaced by their configurations."""
    out = []
    for n in names:
        out.extend(GROUPS.get(n, (n,)))
    return out


def probe_plugin(build, case):
    """Path of the plug-in that holds the probe for the language of the case
    (vhpi_test or vpi_test, which select the probe by TEST_NAME), or None."""
    name = "vhpi_test" if case.lang == "vhdl" else "vpi_test"
    for ext in (".so", ".dll", ".dylib"):
        path = os.path.join(build.lib, name + ext)
        if os.path.exists(path):
            return path
    return None


def probe_env(case):
    """Environment of the probe: the seed follows the case name, so a case
    always sees the same actions.  HDLFUZZ_PROBE_DRIVE=1 lets the probe put
    and force values as well (default: it only observes) and
    HDLFUZZ_PROBE_COUNT sets the number of actions, HDLFUZZ_PROBE_STRICT=1
    logs the delta cycles and keeps the order of the callbacks."""
    seed = zlib.crc32(case.name.encode()) & 0xffffff
    span = int(case.meta.get("end_time_ns", 200)) or 200
    return {
        "TEST_NAME": "vhpi_probe" if case.lang == "vhdl" else "vpi_probe",
        "NVC_PROBE_SEED": str(seed),
        "NVC_PROBE_COUNT": os.environ.get("HDLFUZZ_PROBE_COUNT", "40"),
        "NVC_PROBE_SPAN": str(span),
        "NVC_PROBE_DRIVE": os.environ.get("HDLFUZZ_PROBE_DRIVE", "0"),
        "NVC_PROBE_STRICT": os.environ.get("HDLFUZZ_PROBE_STRICT", "0"),
    }


def case_access_file(case):
    """Path of the access file of a case, or None."""
    name = case.meta.get("access_file")
    if not name:
        return None
    path = os.path.join(case.dir, name)
    return path if os.path.exists(path) else None


@dataclass
class Build:
    """An nvc build directory (bin/nvc-sv, lib/)."""
    path: str
    label: str = "nvc"
    bin: str = ""
    lib: str = ""
    version: str = ""
    caps: Dict[str, bool] = field(default_factory=dict)

    def __post_init__(self):
        self.path = os.path.abspath(self.path)
        self.bin = os.path.join(self.path, "bin", "nvc-sv")
        self.lib = os.path.join(self.path, "lib")
        if not os.path.exists(self.bin):
            raise FileNotFoundError(self.bin)


@dataclass
class Tools:
    """Everything a run needs from the outside world."""
    build: Build
    ghdl: Optional[str] = None            # path of the ghdl binary or None
    iverilog: Optional[str] = None        # Icarus compiler (vvp next to it)
    verilator: Optional[str] = None       # verilator binary
    verilator_every: int = 3              # run Verilator on 1 in N clean cases
    cache_root: str = ""                  # worker-private scratch (JIT cache, tmp)
    timeout: int = TOOL_TIMEOUT
    nvc_run_args: tuple = ()              # extra args of every nvc -r (triage)
    # --baseline: the same configurations also run with another build and
    # every difference to it is reported ("<cfg>-vs-base.<cfg>")
    baseline: Optional["Tools"] = None
    baseline_configs: tuple = ()          # default: the reference config


@dataclass
class RunResult:
    config: str
    outcome: str = "ok"
    stage: str = "run"                    # last stage reached
    rc: int = 0
    text: str = ""                        # merged output of the failing or run stage
    wave: Optional[str] = None            # VCD path, if produced
    wall: float = 0.0
    elab_text: str = ""
    available: bool = True                # False: tool could not handle the case
    # svsim configs (Config.svsim): "svsim" when the SV engine took at least
    # one body of the design, "islands" when no body was taken (every body
    # fell back to the RTL islands for a per-body reason), "" for other
    # configs or when the run printed no engine line (crash, strict error)
    svsim_run: bool = False               # an SV engine config (Config.svsim)
    engine: str = ""
    core_run: bool = False                # a core engine config (Config.core)
    core_regions: int = 0                 # regions run by the core runtime
    svsim_bodies: int = 0                 # bodies run by svsim
    svsim_fallbacks: Tuple[str, ...] = () # per-body fallback reasons
    gold: str = ""                        # sdf_records: the expected records


def worker_env(tools: Tools, extra=None):
    """Environment of one tool call: private JIT cache, cache and tmp dirs."""
    e = dict(os.environ)
    root = tools.cache_root
    if root:
        os.makedirs(root, exist_ok=True)
        st = os.stat(tools.build.bin)
        jit = os.path.join(root, "jit",
                           "%s-%d-%d" % (tools.build.label, st.st_size,
                                         st.st_mtime_ns))
        tmp = os.path.join(root, "tmp")
        xdg = os.path.join(root, "xdg")
        for d in (jit, tmp, xdg):
            os.makedirs(d, exist_ok=True)
        e["NVC_JIT_CACHE_DIR"] = jit
        e["TMPDIR"] = tmp
        e["XDG_CACHE_HOME"] = xdg
    if extra:
        e.update(extra)
    return e


def _no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def parse_size(text):
    """'4G', '512M', '1048576' -> bytes; '' or '0' -> None."""
    text = (text or "").strip().upper()
    if text in ("", "0"):
        return None
    mult = {"K": 1 << 10, "M": 1 << 20, "G": 1 << 30}.get(text[-1], 1)
    return int(float(text.rstrip("KMG")) * mult)


def call(cmd, cwd, env, timeout, vmem=None):
    """Run cmd in its own process group; stderr merged into stdout.
    Returns (rc, text, timed_out, wall).  A timeout kills only that group.
    vmem (bytes) caps the address space of the stage, so a runaway build
    fails that stage instead of taking the whole worker into the memory
    limit of its slot."""
    t0 = time.monotonic()

    def limits():
        _no_core()
        if vmem:
            resource.setrlimit(resource.RLIMIT_AS, (vmem, vmem))
    p = subprocess.Popen(cmd, cwd=cwd, env=env, stdin=subprocess.DEVNULL,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         start_new_session=True, preexec_fn=limits)
    try:
        out, _ = p.communicate(timeout=timeout)
        timed_out = False
    except subprocess.TimeoutExpired:
        try:
            os.killpg(p.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        out, _ = p.communicate()
        timed_out = True
    text = out.decode("utf-8", errors="replace") if out else ""
    return (-9 if timed_out else p.returncode), text, timed_out, \
        time.monotonic() - t0


def classify(rc, text, timed_out):
    """Outcome class (level L0) of one finished stage."""
    if timed_out:
        return "timeout"
    if rc < 0 or CRASH_RE.search(text):
        return "crash"
    if DELTA_LIMIT_RE.search(text) and rc != 0:
        return "deltalimit"
    if UNSUPPORTED_RE.search(text) and rc != 0:
        return "unsupported"
    if rc == 0:
        return "ok"
    return "failure"


def sdf_records_option(build, tools_env):
    """--dump-sdf-records is a long option that --help does not list"""
    _, text, _, _ = call([build.bin, "-e", "--dump-sdf-records"],
                         os.getcwd(), tools_env or dict(os.environ), 30)
    return "unrecognised" not in text


def probe_build(build: Build, tools_env=None):
    """Capability probe from `nvc --help` (cached on the Build)."""
    if build.caps:
        return build.caps
    rc, text, _, _ = call([build.bin, "--help"], os.getcwd(),
                          tools_env or dict(os.environ), 30)
    build.caps = {"report_order": "--report-order" in text,
                  "rtl_islands": "--rtl-islands" in text,
                  "no_island_fast": "--no-island-fast" in text,
                  "two_state_time0": "--2state-time0" in text,
                  "sv_engine": "--sv-engine" in text,
                  # svsim runs with waveforms and plug-ins (no fallback)
                  "svsim_wave": re.search(r"also\s+with\s+--wave", text)
                  is not None,
                  "access": re.search(r'--access(?![-\w])', text) is not None,
                  "access_file": "--access-file" in text,
                  "ieee_warn_limit": "--ieee-warn-limit" in text,
                  "sdf_records": sdf_records_option(build, tools_env),
                  "probe": any(os.path.exists(os.path.join(build.lib, n + e))
                               for n in ("vhpi_test", "vpi_test")
                               for e in (".so", ".dll", ".dylib"))}
    _, vtext, _, _ = call([build.bin, "--version"], os.getcwd(),
                          tools_env or dict(os.environ), 30)
    build.version = (vtext.splitlines() or ["?"])[0]
    return build.caps


# ------------------------------------------------------------------ nvc

def _std_arg(case):
    return ["--std=" + case.std] if case.lang == "vhdl" else []


def _nvc_base(tools, case, workdir):
    # the library 'work' lives in the cwd of each call (the elab dir)
    # The limit on repeated IEEE package warnings counts per call site, which
    # the engines reach differently: compare every warning
    limit = ["--ieee-warn-limit=0"] \
        if tools.build.caps.get("ieee_warn_limit") else []
    return [tools.build.bin, "-L" + tools.build.lib] + limit + \
        _std_arg(case) + ["--work=work"]


def run_nvc(tools: Tools, case, cfg: Config, workdir, elab_done: dict,
            waves=None) -> RunResult:
    """Analyse + elaborate (once per elab key) and run.  The workdir of an
    elab key is shared by the configs that only differ at run time."""
    res = RunResult(cfg.name)
    waves = cfg.waves and case.waves if waves is None else waves
    key = cfg.elab_key()
    base_env = worker_env(tools)
    if cfg.records:
        return run_sdf_records(tools, case, cfg, workdir, base_env)
    if key not in elab_done:
        edir = os.path.join(workdir, "e%d" % len(elab_done))
        os.makedirs(edir, exist_ok=True)
        env = dict(base_env)
        env.update(dict(cfg.elab_env))
        t = 0.0
        rc, text, to, w = call(_nvc_base(tools, case, edir) + ["-a"] +
                               case_files(case, cfg), edir, env,
                               tools.timeout)
        t += w
        stage = "analyse"
        if rc == 0 and not to:
            rc, text, to, w = call(_nvc_base(tools, case, edir) + ["-e"] +
                                   list(cfg.elab_args) +
                                   sdf_args(case, cfg) + [case.top], edir,
                                   env, tools.timeout)
            t += w
            stage = "elab"
        elab_done[key] = (edir, rc, text, to, stage)
    edir, rc, text, to, stage = elab_done[key]
    if rc != 0 or to:
        res.stage, res.rc, res.text = stage, rc, text
        res.outcome = _stage_fail(rc, text, to)
        return res
    res.elab_text = text
    wave = os.path.join(workdir, "wave_%s.vcd" % cfg.name)
    run_args = list(cfg.run_args)
    if any("{access_file}" in a for a in run_args):
        af = case_access_file(case)
        if af is None:
            res.available, res.outcome = False, "unsupported"
            res.text = "case has no access file"
            return res
        run_args = [a.replace("{access_file}", af) for a in run_args]
    cmd = _nvc_base(tools, case, edir) + ["-r"] + run_args + \
        list(tools.nvc_run_args)
    env = dict(base_env)
    env.update(dict(cfg.run_env))
    if cfg.svsim:
        # a design-wide fallback to the islands is an error, and the engine
        # of every body is printed (see parse_svsim_stats)
        env["NVC_SVSIM_STRICT"] = "1"
        env["NVC_SVSIM_STATS"] = "1"
    if cfg.core:
        env["NVC_SV_CORE_STATS"] = "1"
    if cfg.probe:
        plugin = probe_plugin(tools.build, case)
        if plugin is None:
            res.available, res.outcome = False, "unsupported"
            res.text = "build lacks the probe plug-in for " + case.lang
            return res
        cmd.append("--load=" + plugin)
        env.update(probe_env(case))
        if cfg.byname:
            env["NVC_PROBE_BYNAME"] = "1"
    cmd += ["--stop-time=" + case.stop_time, "--stop-delta=%d" % STOP_DELTA]
    if waves:
        cmd += ["--wave=" + wave, "--format=vcd", "--dump-arrays"]
    cmd += [case.top]
    rc, text, to, w = call(cmd, edir, env, tools.timeout)
    if cfg.svsim:
        res.svsim_run = True
        text = parse_svsim_stats(res, text)
    if cfg.core:
        res.core_run = True
    if cfg.core:
        text = parse_core_stats(res, text)
    res.stage, res.rc, res.text, res.wall = "run", rc, text, w
    res.outcome = finished(case, classify(rc, text, to), text)
    if waves and os.path.exists(wave):
        res.wave = wave
    return res


def case_files(case, cfg):
    """Source files of a run: the baked design replaces dut.sv"""
    if cfg.baked:
        return [os.path.join(case.dir, n) for n in case.meta["baked_files"]]
    return case.files


def sdf_args(case, cfg):
    """Elaboration arguments of an SDF run (tiers S1D, S1E, S1C)"""
    if not cfg.sdf:
        return []
    arg = case.meta["sdf_arg"]
    name = arg.rsplit("=", 1)[-1]
    arg = arg[:len(arg) - len(name)] + os.path.join(case.dir, name)
    return ["--sdf=" + arg, "--delay=" + case.meta.get("sdf_delay", "typ")]


RECORD_RE = re.compile(r"^[IPUNDTR] ")


def run_sdf_records(tools, case, cfg, workdir, base_env):
    """Analyse and elaborate with --dump-sdf-records: the text of the result
    is the records, res.gold the ones the generator expects"""
    res = RunResult(cfg.name)
    edir = os.path.join(workdir, "rec")
    os.makedirs(edir, exist_ok=True)
    rc, text, to, w = call(_nvc_base(tools, case, edir) + ["-a"] +
                           case.files, edir, base_env, tools.timeout)
    stage = "analyse"
    if rc == 0 and not to:
        rc, text, to, w = call(_nvc_base(tools, case, edir) + ["-e"] +
                               sdf_args(case, cfg) +
                               ["--dump-sdf-records", case.top], edir,
                               base_env, tools.timeout)
        stage = "elab"
    res.stage, res.rc, res.wall = stage, rc, w
    if rc != 0 or to:
        res.text = text
        res.outcome = _stage_fail(rc, text, to)
        return res
    res.text = "\n".join(l for l in text.splitlines()
                         if RECORD_RE.match(l)) + "\n"
    with open(os.path.join(case.dir, case.meta["records_gold"])) as f:
        res.gold = f.read()
    return res


SVSIM_TAKEN_RE = re.compile(r'^SVSIM: (\S+) svsim \((\d+) cones\)$')
SVSIM_FALLBACK_RE = re.compile(r'^SVSIM: (\S+) islands \((.*)\)$')


def parse_svsim_stats(res: RunResult, text):
    """Engine of an svsim run from the NVC_SVSIM_STATS lines (taken bodies,
    per-body fallback reasons); returns the text without those lines, which
    the reference runs do not print."""
    keep = []
    for line in text.splitlines():
        m = SVSIM_TAKEN_RE.match(line)
        if m:
            res.svsim_bodies += 1
            continue
        m = SVSIM_FALLBACK_RE.match(line)
        if m:
            res.svsim_fallbacks += (m.group(2),)
            continue
        if line.startswith("SVSIM"):
            continue
        keep.append(line)
    if res.svsim_bodies:
        res.engine = "svsim"
    elif res.svsim_fallbacks:
        res.engine = "islands"
    return "\n".join(keep) + ("\n" if text.endswith("\n") else "")


CORE_RT_RE = re.compile(r'^SVCORE-RT: regions=(\d+) ')


# the other lines of the statistics (indented detail lines of the SVCORE-*
# summaries)
CORE_NOISE_RE = re.compile(
    r'^\s*(SVCORE|opt-region\[|sched\[|clk_dom\[|arst_dom\[|region\[|'
    r'comb\[|ff_bank\[|mw_bank\[|op-hist:|case_sel:|\.\.\. \()')


def parse_core_stats(res: RunResult, text):
    """Engine of a core run from the NVC_SV_CORE_STATS lines (regions the
    core runtime ran); returns the text without the SVCORE lines, which the
    reference runs do not print."""
    keep = []
    for line in text.splitlines():
        m = CORE_RT_RE.match(line)
        if m:
            res.core_regions += int(m.group(1))
            continue
        if CORE_NOISE_RE.match(line):
            continue
        keep.append(line)
    res.engine = "core" if res.core_regions else "islands"
    return "\n".join(keep) + ("\n" if text.endswith("\n") else "")


def _stage_fail(rc, text, to):
    """A failed analysis/elaboration: reject unless it is a crash, timeout or
    a 'sorry' (unsupported)."""
    o = classify(rc, text, to)
    return "reject" if o in ("failure", "deltalimit") else o


# ----------------------------------------------------------------- GHDL

def ghdl_std(case):
    return {"1993": "93", "2002": "02", "2008": "08", "2019": "19"}.get(
        case.std, case.std)


def run_ghdl(tools: Tools, case, cfg: Config, workdir, waves=None) -> RunResult:
    res = RunResult(cfg.name)
    if case.lang != "vhdl" or not tools.ghdl:
        res.available = False
        res.outcome = "unsupported"
        return res
    waves = cfg.waves and case.waves if waves is None else waves
    gd = os.path.join(workdir, "ghdl")
    os.makedirs(gd, exist_ok=True)
    env = worker_env(tools)
    std = "--std=" + ghdl_std(case)
    g = tools.ghdl
    rc, text, to, w = call([g, "-a", std, "--workdir=" + gd] + case.files,
                           gd, env, tools.timeout)
    stage = "analyse"
    if rc == 0 and not to:
        rc, text, to, w2 = call([g, "-e", std, "--workdir=" + gd, case.top],
                                gd, env, tools.timeout)
        w += w2
        stage = "elab"
    if rc != 0 or to:
        # an analysis or elaboration problem drops the tool for this case
        res.stage, res.rc, res.text, res.available = stage, rc, text, False
        res.outcome = _stage_fail(rc, text, to)
        return res
    wave = os.path.join(gd, "wave_ghdl.vcd")
    cmd = [g, "-r", std, "--workdir=" + gd, case.top,
           "--stop-time=" + case.stop_time, "--stop-delta=%d" % STOP_DELTA,
           "--ieee-asserts=disable"]
    if waves:
        cmd.append("--vcd=" + wave)
    rc, text, to, w = call(cmd, gd, env, tools.timeout)
    res.stage, res.rc, res.text, res.wall = "run", rc, text, w
    res.outcome = finished(case, classify(rc, text, to), text)
    if waves and os.path.exists(wave):
        res.wave = wave
    return res


# --------------------------------------------------------------- Icarus

def _unavailable(cfg, why):
    return RunResult(cfg.name, outcome="unsupported", available=False,
                     text=why)


def run_icarus(tools: Tools, case, cfg: Config, workdir,
               waves=None) -> RunResult:
    """iverilog -g2012 + vvp.  A compile error drops the tool for the case
    (an Icarus limitation is not an nvc finding); its text is kept."""
    if case.lang != "sv" or not tools.iverilog:
        return _unavailable(cfg, "no icarus" if case.lang == "sv"
                            else "not an SV case")
    res = RunResult(cfg.name)
    waves = cfg.waves and case.waves if waves is None else waves
    d = os.path.join(workdir, "icarus")
    os.makedirs(d, exist_ok=True)
    env = worker_env(tools)
    vvp = os.path.join(os.path.dirname(tools.iverilog), "vvp")
    rc, text, to, w = call([tools.iverilog, "-g2012", "-DFZ_DUMPVARS",
                            "-o", "sim.vvp"] +
                           case.files, d, env, tools.timeout)
    if rc != 0 or to:
        res.stage, res.rc, res.text, res.available = "analyse", rc, text, \
            False
        res.outcome = _stage_fail(rc, text, to)
        return res
    cmd = [vvp, "-n", "sim.vvp"] + (["+fzvcd"] if waves else [])
    rc, text, to, w = call(cmd, d, env, tools.timeout)
    res.stage, res.rc, res.text, res.wall = "run", rc, text, w
    res.outcome = finished(case, classify(rc, text, to), text)
    wave = os.path.join(d, "fz.vcd")
    if waves and os.path.exists(wave):
        res.wave = wave
    return res


# ------------------------------------------------------------ Verilator

VERILATOR_FLAGS = ("--binary", "--timing", "-Wno-fatal", "-Wno-lint",
                   "-Wno-style", "--x-assign", "0", "--x-initial", "0",
                   "-O0", "--no-assert-case", "--build-jobs", "1",
                   "-MAKEFLAGS",
                   "OPT_FAST=-O0 OPT_SLOW=-O0 OPT_GLOBAL=-O0")


def verilator_wanted(tools: Tools, case):
    """Verilator is 2-state and costs ~5 s per case: only clean cases, and
    of those 1 in verilator_every (by seed, else by name)."""
    if not tools.verilator or case.lang != "sv" or \
       not case.meta.get("clean"):
        return False
    n = max(1, tools.verilator_every)
    key = case.meta.get("seed")
    if key is None:
        key = int(hashlib.sha256(case.name.encode()).hexdigest()[:8], 16)
    return key % n == 0


def run_verilator(tools: Tools, case, cfg: Config, workdir) -> RunResult:
    if not verilator_wanted(tools, case):
        return _unavailable(cfg, "verilator: not selected (4-state case, "
                            "sampling or no binary)")
    res = RunResult(cfg.name)
    d = os.path.join(workdir, "verilator")
    os.makedirs(d, exist_ok=True)
    env = worker_env(tools)
    rc, text, to, w = call([tools.verilator] + list(VERILATOR_FLAGS) +
                           ["--Mdir", "vl", "--top-module", case.top, "-o",
                            "vt"] + case.files, d, env,
                           max(tools.timeout, 120))
    if rc != 0 or to:
        res.stage, res.rc, res.text, res.available = "analyse", rc, text, \
            False
        res.outcome = _stage_fail(rc, text, to)
        return res
    rc, text, to, w = call([os.path.join(d, "vl", "vt")], d, env,
                           tools.timeout)
    res.stage, res.rc, res.text, res.wall = "run", rc, text, w
    res.outcome = finished(case, classify(rc, text, to), text)
    return res


# ------------------------------------------------------------- one case

def run_case(tools: Tools, case, config_names=None, workdir=None,
             configs=None) -> Dict[str, RunResult]:
    """Run all configs of a case; returns name -> RunResult."""
    configs = configs or CONFIGS
    if config_names is None:
        config_names = default_configs(case.lang)
    workdir = workdir or os.path.join(tools.cache_root or ".", "case-" +
                                      case.name)
    os.makedirs(workdir, exist_ok=True)
    elab_done: dict = {}
    out = {}
    for name in config_names:
        cfg = configs[name]
        missing = [c for c in cfg.needs
                   if not probe_build(tools.build, worker_env(tools)).get(c)] \
            if cfg.tool == "nvc" else []
        if missing:
            # an older build without the option: the config is not run
            out[name] = RunResult(name, outcome="unsupported",
                                  available=False,
                                  text="build lacks " + ",".join(missing))
        elif cfg.tool == "ghdl":
            out[name] = run_ghdl(tools, case, cfg, workdir)
        elif cfg.tool == "icarus":
            out[name] = run_icarus(tools, case, cfg, workdir)
        elif cfg.tool == "verilator":
            out[name] = run_verilator(tools, case, cfg, workdir)
        else:
            out[name] = run_nvc(tools, case, cfg, workdir, elab_done)
    if tools.baseline is not None:
        out.update(run_baseline(tools, case, config_names, workdir, configs))
    return out


def baseline_names(tools, config_names):
    """Configurations that run on the baseline build: --baseline-configs,
    else the reference configuration (HDLFUZZ_REF, default "ref")."""
    want = tools.baseline_configs or \
        (os.environ.get("HDLFUZZ_REF") or "ref",)
    return [n for n in want if n in config_names]


def run_baseline(tools: Tools, case, config_names, workdir, configs):
    """Results "base.<cfg>" of the baseline build (nvc configurations)."""
    out = {}
    base = tools.baseline
    elab_done: dict = {}
    bdir = os.path.join(workdir, "base")
    os.makedirs(bdir, exist_ok=True)
    for name in baseline_names(tools, config_names):
        cfg = configs[name]
        if cfg.tool != "nvc":
            continue
        caps = probe_build(base.build, worker_env(base))
        missing = [c for c in cfg.needs if not caps.get(c)]
        if missing:
            r = RunResult(name, outcome="unsupported", available=False,
                          text="baseline build lacks " + ",".join(missing))
        else:
            r = run_nvc(base, case, cfg, bdir, elab_done)
        r.config = "base." + name
        r.text = rebase_text(r.text, base, tools)
        out[r.config] = r
    return out


def rebase_text(text, base, tools):
    """Output of the baseline build with its build directory written as
    the current build's ("loading plugin <build>/lib/vhpi_test.so" is not
    a behaviour change)."""
    if not text or base.build.path == tools.build.path:
        return text
    return text.replace(base.build.path + os.sep,
                        tools.build.path + os.sep)


def island_stats(tools: Tools, case, workdir):
    """Fused-process share of the DUT from NVC_DUMP_ISLANDS=1 at elaboration
    (not compared; statistics only).  The testbench has its own islands that
    would dilute the share, so only scopes below the DUT instance count."""
    d = os.path.join(workdir, "stats")
    os.makedirs(d, exist_ok=True)
    env = worker_env(tools, {"NVC_DUMP_ISLANDS": "1"})
    base = _nvc_base(tools, case, d)
    rc, text, to, _ = call(base + ["-a"] + case.files, d, env, tools.timeout)
    if rc == 0 and not to:
        rc, text, to, _ = call(base + ["-e", case.top], d, env, tools.timeout)
    return parse_island_stats(text, "WORK.%s.DUT" % case.top.upper())


def parse_island_stats(text, dut_scope=None):
    """Island statistics of a dump.  With dut_scope (upper-case path of the
    DUT instance, e.g. WORK.FZ_TB.DUT) only that scope and the ones below it
    are counted; without it every scope is.  Returns fused/total processes,
    islands, the reject reasons (shape/prune/... keyword) and the number of
    islands per mode."""
    st = dict(fused_procs=0, total_procs=0, islands=0, rejects={}, modes={},
              a_variant=0)

    def mine(scope):
        return dut_scope is None or scope == dut_scope or \
            scope.startswith(dut_scope + ".")

    for line in text.splitlines():
        # SV: per module "ISLAND_MODULE <name> (<unit>): islands=N
        # procs=F/T"; the testbench module is not counted
        m = re.match(r'ISLAND_MODULE (\S+) \(.*?\): islands=(\d+) '
                     r'procs=(\d+)/(\d+)', line)
        if m:
            if m.group(1) != "fz_tb":
                st["islands"] += int(m.group(2))
                st["fused_procs"] += int(m.group(3))
                st["total_procs"] += int(m.group(4))
            continue
        m = re.search(r'VHDL_ISLAND_ELAB: (\S+) .*?islands=(\d+) '
                      r'fused_procs=(\d+)/(\d+)', line)
        if m and mine(m.group(1)):
            st["islands"] += int(m.group(2))
            st["fused_procs"] += int(m.group(3))
            st["total_procs"] += int(m.group(4))
            continue
        m = re.search(r'VHDL_ISLAND_REJECT: (\S+) reason=([\w-]+)', line)
        if m and mine(m.group(1)):
            r = m.group(2)
            st["rejects"][r] = st["rejects"].get(r, 0) + 1
            continue
        m = re.search(r'VHDL_ISLAND_INFO: (\S+) .*?mode=(\w+)', line)
        if m and mine(m.group(1)):
            md = m.group(2)
            st["modes"][md] = st["modes"].get(md, 0) + 1
            if "a_variant=yes" in line:
                st["a_variant"] += 1
    return st
