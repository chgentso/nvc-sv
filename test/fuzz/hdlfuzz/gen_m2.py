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

"""Tier M2: mixed-language boundary stress designs with a pure-VHDL oracle.

Generates 2- and 3-level mixed VHDL <-> SystemVerilog / Verilog-2005
hierarchies (VHDL->SV->VHDL, SV->VHDL->SV, VHDL->Verilog->VHDL, plus 2-level
variants) stressing boundary families beyond M1's std_logic/strength focus:

  1. Rich port types: bit, bit_vector (downto & ascending to), boolean,
     integer (signed), real (exact quarter-step values), std_logic,
     std_logic_vector (downto & ascending to), signed, unsigned, and
     tri-state inout std_logic / std_logic_vector.
  2. Parameterized Verilog/SV modules with integer, expression-dependent
     (W*2, W+2), and string ("FAST"/"SLOW"/"MINI") defaults instantiated
     directly from VHDL (`entity work.<mod>`) with both omitted defaults
     and explicit `generic map` overrides (plus `open` output ports).
  3. Escaped / VHDL-keyword / mixed-case port names (`\\next\\`, `\\in\\`,
     `\\In\\`, `\\out\\`, `\\End\\`, `\\in_\\`, `\\bus\\`, `\\mod\\`, ...)
     bound to Verilog/SV ports.
  4. t=0+ (`10 ps`) settled combinational propagation through `always_comb`,
     continuous `assign`, and multi-hop child->mid->parent pass-through,
     plus multi-cycle clocked state (rising & falling edges, sync reset).
  5. 3-layer pass-through and mixed clocking with mixed in/out/inout ports.

From the exact same IR, every case is emitted twice:
  - Mixed design: `m<k>.{vhd,sv,v}`
  - Pure-VHDL oracle: `or_m<k>.vhd` (run in both NVC and GHDL)

Every module prints canonical sample lines at 10 ps (t=0+ settled) and at
every clock cycle (+500 ps):
  `FZM <time_ps> <mod> <tok0> <tok1> ...`
Quarter-step reals are printed as exact scaled integers (`r * 4.0`) so VHDL,
SystemVerilog, NVC, and GHDL produce bit-for-bit identical output.
"""

import json
import os

from . import prng

FORMAT = 1
TIER = "M2"
PERIOD = 10000          # ps (10 ns)
HALF = PERIOD // 2      # ps (5 ns)
T0_SAMPLE = 10          # ps (t=0+ settled)
SAMPLE_OFF = 500        # ps into each cycle
STIM_OFFS = (2000, 3000, 7000, 8000)

# Exact quarter-step reals (all exact in IEEE-754 binary64, r*4.0 is an exact int)
REAL_VALS = (-4.0, -2.5, -1.25, -0.5, 0.0, 0.25, 0.5, 1.25, 1.5, 2.75, 4.0)
REAL_DELTAS = (-1.5, -0.75, -0.25, 0.25, 0.5, 0.75, 1.25)

# VHDL keyword / mixed-case names that are valid unescaped Verilog/SV identifiers
KW_POOL = (
    "next", "in", "out", "In", "End", "in_", "bus", "mod",
    "select", "signal", "port", "map", "range", "loop", "exit",
    "open", "is", "of", "to", "downto", "rem", "abs",
)

# All rich port type kinds
RICH_TYPES = (
    "bit", "bv_down", "bv_asc", "bool", "int", "real",
    "sl", "slv_down", "slv_asc", "signed", "unsigned",
)


def _vhdl_id(name, escaped=False):
    if escaped:
        return "\\%s\\" % name
    return name


def _is_vec_type(t):
    return t in ("bv_down", "bv_asc", "slv_down", "slv_asc", "signed", "unsigned")


def _is_asc_type(t):
    return t in ("bv_asc", "slv_asc")


def _vhdl_type_str(t, w):
    if t == "bit":
        return "bit"
    if t == "bv_down":
        return "bit_vector(%d downto 0)" % (w - 1)
    if t == "bv_asc":
        return "bit_vector(0 to %d)" % (w - 1)
    if t == "bool":
        return "boolean"
    if t == "int":
        return "integer"
    if t == "real":
        return "real"
    if t == "sl":
        return "std_logic"
    if t == "slv_down":
        return "std_logic_vector(%d downto 0)" % (w - 1)
    if t == "slv_asc":
        return "std_logic_vector(0 to %d)" % (w - 1)
    if t == "signed":
        return "signed(%d downto 0)" % (w - 1)
    if t == "unsigned":
        return "unsigned(%d downto 0)" % (w - 1)
    raise ValueError(t)


def _vhdl_lit(t, w, val):
    if t in ("bit", "sl"):
        return "'%s'" % val
    if t in ("bv_down", "bv_asc", "slv_down", "slv_asc"):
        return '"%s"' % val
    if t == "signed":
        return "to_signed(%d, %d)" % (val, w)
    if t == "unsigned":
        return "to_unsigned(%d, %d)" % (val, w)
    if t == "bool":
        return "true" if val else "false"
    if t == "int":
        return str(val)
    if t == "real":
        return "%.4f" % val
    raise ValueError(t)


def _sv_lit(t, w, val):
    if t in ("bit", "sl"):
        return "1'b%s" % val.lower()
    if t in ("bv_down", "bv_asc", "slv_down", "slv_asc"):
        return "%d'b%s" % (w, val.lower())
    if t == "signed":
        if val < 0:
            return "-%d'sd%d" % (w, -val)
        return "%d'sd%d" % (w, val)
    if t == "unsigned":
        return "%d'd%d" % (w, val)
    if t == "bool":
        return "1'b1" if val else "1'b0"
    if t == "int":
        return str(val)
    if t == "real":
        return "%.4f" % val
    raise ValueError(t)


def _sv_type_decl(t, w, is_sv, is_var=False, is_port=False, direction="in"):
    """Return SV/Verilog declaration prefix (without identifier)."""
    if t == "real":
        return "real "
    if t == "int":
        if not is_sv:
            kw = ("reg" if is_var else "wire")
            if is_port and direction != "out":
                kw = "wire"
            return "%s signed [31:0] " % kw
        return "integer "
    if t == "signed":
        kw = ("logic" if is_sv else "reg") if is_var else ("wire" if is_port and direction != "out" else ("logic" if is_sv and is_var else "wire"))
        if is_port:
            if direction == "out" and is_var:
                kw = "logic" if is_sv else "reg"
            else:
                kw = "wire"
        return "%s signed [%d:0] " % (kw, w - 1)
    if t in ("bv_down", "bv_asc", "slv_down", "slv_asc", "unsigned"):
        if is_port:
            if direction == "out" and is_var:
                kw = "logic" if is_sv else "reg"
            else:
                kw = "wire"
        else:
            kw = ("logic" if is_sv else "reg") if is_var else "wire"
        return "%s [%d:0] " % (kw, w - 1)
    # 1-bit scalar: bit, sl, bool
    if is_port:
        if direction == "out" and is_var:
            kw = "logic" if is_sv else "reg"
        else:
            kw = "wire"
    else:
        kw = ("logic" if is_sv else "reg") if is_var else "wire"
    return "%s " % kw


def _rand_val(r, t, w):
    if t in ("bit", "sl"):
        return r.choice(["0", "1"])
    if t in ("bv_down", "bv_asc", "slv_down", "slv_asc"):
        return r.bits(w, "01")
    if t == "bool":
        return r.choice([False, True])
    if t == "int":
        return r.range(-40, 40)
    if t == "real":
        return r.choice(REAL_VALS)
    if t == "signed":
        lo = -(1 << (w - 1)) + 2
        hi = (1 << (w - 1)) - 2
        return r.range(lo, hi)
    if t == "unsigned":
        return r.range(0, (1 << w) - 1)
    raise ValueError(t)


def _zero_val(t, w):
    if t in ("bit", "sl"):
        return "0"
    if t in ("bv_down", "bv_asc", "slv_down", "slv_asc"):
        return "0" * w
    if t == "bool":
        return False
    if t in ("int", "signed", "unsigned"):
        return 0
    if t == "real":
        return 0.0
    raise ValueError(t)


class GenM2:
    def __init__(self, seed):
        self.seed = seed
        self.rng = prng.Rng(seed)
        self.features = set()

    def _pick_ports(self, r, n_ports, allow_kw, lang_a, lang_b, has_v2005=False):
        """Generate a list of typed boundary channels (in + comb_out + reg_out)."""
        # Ensure strong coverage of diverse types in every case
        types = [t for t in RICH_TYPES if not (has_v2005 and t == "real")]
        r.shuffle(types)
        chosen = types[:n_ports]
        # Make sure we almost always include real, int, asc, and bool/bit
        must = []
        if not has_v2005 and r.chance(85):
            must.append("real")
        if r.chance(85):
            must.append("int")
        if r.chance(80):
            must.append(r.choice(["slv_asc", "bv_asc"]))
        if r.chance(75):
            must.append(r.choice(["bool", "bit"]))
        if r.chance(70):
            must.append(r.choice(["signed", "unsigned"]))
        for m in must:
            if m not in chosen:
                chosen.pop()
                chosen.insert(0, m)

        used_vhdl = {("basic", x) for x in ("clk", "rst", "io_en", "io_drv", "io_bus")}
        used_sv = {"clk", "rst", "io_en", "io_drv", "io_bus"}

        def _port_key(name, esc):
            return ("esc", name) if esc else ("basic", name.lower())

        def _can_use(name, esc):
            return _port_key(name, esc) not in used_vhdl and name not in used_sv

        def _claim(name, esc):
            used_vhdl.add(_port_key(name, esc))
            used_sv.add(name)

        def _claim_basic(base):
            cand = base
            n = 0
            while not _can_use(cand, False):
                n += 1
                cand = "%s_%d" % (base, n)
            _claim(cand, False)
            return cand

        kw_avail = list(KW_POOL)
        r.shuffle(kw_avail)
        # Occasionally include both "In" and "in" on the same boundary!
        # Reserve both up front so idx==0's output port cannot collide with idx==1's "in".
        pair_kw = allow_kw and r.chance(40) and len(chosen) >= 2
        if pair_kw:
            _claim("In", True)
            _claim("in", True)

        channels = []
        for idx, t in enumerate(chosen):
            w = 1
            if _is_vec_type(t):
                w = r.choice([4, 5, 6, 8]) if t in ("signed", "unsigned") else r.choice([3, 4, 5, 6])
            use_kw_in = allow_kw and r.chance(45)
            use_kw_out = allow_kw and r.chance(35)
            if pair_kw and idx == 0:
                in_name, in_esc = "In", True
                self.features.add("kw:case_pair")
            elif pair_kw and idx == 1:
                in_name, in_esc = "in", True
            elif use_kw_in and kw_avail:
                cand = None
                while kw_avail:
                    c = kw_avail.pop()
                    if _can_use(c, True):
                        cand = c
                        break
                if cand:
                    in_name, in_esc = cand, True
                    _claim(cand, True)
                    self.features.add("kw:escaped")
                else:
                    in_name, in_esc = _claim_basic("pi%d" % idx), False
            else:
                in_name, in_esc = _claim_basic("pi%d" % idx), False

            if use_kw_out and kw_avail:
                cand = None
                while kw_avail:
                    c = kw_avail.pop()
                    if _can_use(c, True):
                        cand = c
                        break
                if cand:
                    co_name, co_esc = cand, True
                    _claim(cand, True)
                    self.features.add("kw:escaped")
                else:
                    co_name, co_esc = _claim_basic("po%d" % idx), False
            else:
                co_name, co_esc = _claim_basic("po%d" % idx), False

            ro_name = _claim_basic("pr%d" % idx)
            # Pick deterministic operation for comb and reg
            op = self._pick_op(r, t, w)
            reg_edge = r.choice(["pos", "neg"])
            self.features.add("type:" + t)
            self.features.add("edge:" + reg_edge)
            channels.append({
                "idx": idx,
                "type": t,
                "w": w,
                "in_name": in_name,
                "in_esc": in_esc,
                "co_name": co_name,
                "co_esc": co_esc,
                "ro_name": ro_name,
                "op": op,
                "reg_edge": reg_edge,
                "init": _rand_val(r, t, w),
                "rst_val": _rand_val(r, t, w),
            })
        return channels

    def _pick_op(self, r, t, w):
        if t in ("bit", "sl", "bool"):
            return {"k": r.choice(["inv", "id"])}
        if t in ("bv_down", "bv_asc", "slv_down", "slv_asc"):
            k = r.choice(["inv", "rotl", "xor"])
            mask = r.bits(w, "01")
            return {"k": k, "mask": mask}
        if t == "int":
            k = r.choice(["add", "sub", "neg"])
            return {"k": k, "c": r.range(1, 9)}
        if t == "real":
            k = r.choice(["add", "neg", "double"])
            return {"k": k, "c": r.choice(REAL_DELTAS)}
        if t == "signed":
            k = r.choice(["add1", "sub1", "inv"])
            return {"k": k}
        if t == "unsigned":
            k = r.choice(["add1", "inv"])
            return {"k": k}
        raise ValueError(t)

    def generate(self):
        r = self.rng.fork("m2")
        topo = r.weighted([
            ("vhdl-sv-vhdl", 28),
            ("sv-vhdl-sv", 28),
            ("vhdl-v-vhdl", 16),
            ("vhdl-sv", 12),
            ("sv-vhdl", 10),
            ("vhdl-v", 6),
        ])
        langs = topo.split("-")
        self.features.add("topo:" + topo)
        self.features.add("depth:%d" % len(langs))

        cycles = r.range(6, 10)
        end_ps = cycles * PERIOD + 3000
        has_rst = r.chance(80)
        has_inout = r.chance(85)
        inout_w = r.choice([1, 4]) if has_inout else 0
        if has_inout:
            self.features.add("inout:%d" % inout_w)

        # Escaped port names work on VHDL->SV/V component bindings (and pure-VHDL)
        n_ch = r.range(4, 7)
        allow_kw = (langs[0] == "vhdl")
        channels = self._pick_ports(r, n_ch, allow_kw, langs[0], langs[1],
                                    has_v2005=("v" in langs))

        # For 3-level hierarchies, choose which channels pass straight through mid from leaf
        passthru_idxs = []
        if len(langs) == 3:
            for ch in channels:
                if r.chance(60):
                    passthru_idxs.append(ch["idx"])
            if not passthru_idxs:
                passthru_idxs.append(channels[0]["idx"])
            self.features.add("passthru3")

        # Parameterized Verilog/SV child directly instantiated from VHDL
        param_mod = None
        if langs[0] == "vhdl" and r.chance(85):
            w_def = r.choice([6, 8, 10, 12])
            w_ovr = r.choice([x for x in (4, 6, 8, 10, 12) if x != w_def])
            mode_def = r.choice(["FAST", "MINI"])
            mode_ovr = "SLOW" if mode_def != "SLOW" else "FAST"
            dw_expr = r.choice(["mul2", "add2"])
            use_v2005 = (langs[1] == "v") or r.chance(30)
            override_mode = r.chance(60)
            param_mod = {
                "name": "mp",
                "lang": "v" if use_v2005 else "sv",
                "w_def": w_def,
                "w_ovr": w_ovr,
                "mode_def": mode_def,
                "mode_ovr": mode_ovr,
                "override_mode": override_mode,
                "dw_expr": dw_expr,
                "init_def": r.bits(w_def, "01"),
                "init_ovr": r.bits(w_ovr, "01"),
            }
            self.features.add("param:direct")
            self.features.add("param:dw_" + dw_expr)
            if override_mode:
                self.features.add("param:mode_ovr")

        # Always-comb style for SV modules
        use_always_comb = r.chance(70)
        if use_always_comb and "sv" in langs:
            self.features.add("sv:always_comb")

        # Stimulus events
        stim = []
        if has_rst:
            t = PERIOD + r.choice(STIM_OFFS)
            stim.append([t, "rst", "0"])
        for ch in channels:
            for c in range(cycles):
                if r.chance(65):
                    t = c * PERIOD + r.choice(STIM_OFFS)
                    stim.append([t, "st_%d" % ch["idx"],
                                 _rand_val(r, ch["type"], ch["w"])])
        if param_mod:
            for c in range(cycles):
                if r.chance(60):
                    t = c * PERIOD + r.choice(STIM_OFFS)
                    stim.append([t, "st_pdef", r.bits(param_mod["w_def"], "01")])
                if r.chance(60):
                    t = c * PERIOD + r.choice(STIM_OFFS)
                    stim.append([t, "st_povr", r.bits(param_mod["w_ovr"], "01")])
        if has_inout:
            # Mutually exclusive driver select: 0=none(Z), 1=top, 2=child
            for c in range(cycles):
                t = c * PERIOD + r.choice(STIM_OFFS)
                sel = r.choice([0, 1, 2])
                val_top = r.bits(inout_w, "01")
                val_ch = r.bits(inout_w, "01")
                stim.append([t, "io_ctl", [sel, val_top, val_ch]])
        stim.sort(key=lambda x: x[0])
        seen, dedup = set(), []
        for ev in stim:
            key = (ev[0], ev[1])
            if key not in seen:
                seen.add(key)
                dedup.append(ev)

        return {
            "seed": self.seed,
            "tier": TIER,
            "topo": topo,
            "langs": langs,
            "top": "m0",
            "top_lang": langs[0],
            "period_ps": PERIOD,
            "cycles": cycles,
            "end_ps": end_ps,
            "has_rst": has_rst,
            "has_inout": has_inout,
            "inout_w": inout_w,
            "channels": channels,
            "passthru_idxs": passthru_idxs,
            "param_mod": param_mod,
            "use_always_comb": use_always_comb,
            "stim": dedup,
            "features": sorted(self.features),
        }


# ============================================================ Emitters

def _vhdl_op_expr(ch, sig_expr, extra_shift=False):
    t, w, op = ch["type"], ch["w"], ch["op"]
    k = op["k"]
    if t in ("bit", "sl", "bool"):
        if k == "inv" and not extra_shift:
            return "(not %s)" % sig_expr
        if k == "id" and extra_shift:
            return "(not %s)" % sig_expr
        return sig_expr
    if t in ("bv_down", "bv_asc", "slv_down", "slv_asc"):
        if k == "inv":
            return "(not %s)" % sig_expr
        if k == "rotl":
            if _is_asc_type(t):
                return "(%s(1 to %d) & %s(0))" % (sig_expr, w - 1, sig_expr)
            return "(%s(%d downto 0) & %s(%d))" % (sig_expr, w - 2, sig_expr, w - 1)
        if k == "xor":
            return "(%s xor \"%s\")" % (sig_expr, op["mask"])
    if t == "int":
        c = op["c"] + (1 if extra_shift else 0)
        if k == "add":
            return "(%s + %d)" % (sig_expr, c)
        if k == "sub":
            return "(%s - %d)" % (sig_expr, c)
        return "(-%s)" % sig_expr
    if t == "real":
        c = op["c"]
        if k == "add":
            return "(%s + (%.4f))" % (sig_expr, c)
        if k == "neg":
            return "(-%s)" % sig_expr
        return "(%s * 2.0)" % sig_expr
    if t == "signed":
        if k == "add1":
            return "(%s + 1)" % sig_expr
        if k == "sub1":
            return "(%s - 1)" % sig_expr
        return "(not %s)" % sig_expr
    if t == "unsigned":
        if k == "add1":
            return "(%s + 1)" % sig_expr
        return "(not %s)" % sig_expr
    raise ValueError(t)


def _sv_op_expr(ch, sig_expr, extra_shift=False):
    t, w, op = ch["type"], ch["w"], ch["op"]
    k = op["k"]
    if t in ("bit", "sl", "bool"):
        if k == "inv" and not extra_shift:
            return "(~%s)" % sig_expr
        if k == "id" and extra_shift:
            return "(~%s)" % sig_expr
        return sig_expr
    if t in ("bv_down", "bv_asc", "slv_down", "slv_asc"):
        if k == "inv":
            return "(~%s)" % sig_expr
        if k == "rotl":
            return "{%s[%d:0], %s[%d]}" % (sig_expr, w - 2, sig_expr, w - 1)
        if k == "xor":
            return "(%s ^ %d'b%s)" % (sig_expr, w, op["mask"])
    if t == "int":
        c = op["c"] + (1 if extra_shift else 0)
        if k == "add":
            return "(%s + %d)" % (sig_expr, c)
        if k == "sub":
            return "(%s - %d)" % (sig_expr, c)
        return "(-%s)" % sig_expr
    if t == "real":
        c = op["c"]
        if k == "add":
            return "(%s + (%.4f))" % (sig_expr, c)
        if k == "neg":
            return "(-%s)" % sig_expr
        return "(%s * 2.0)" % sig_expr
    if t == "signed":
        if k == "add1":
            return "(%s + %d'sd1)" % (sig_expr, w)
        if k == "sub1":
            return "(%s - %d'sd1)" % (sig_expr, w)
        return "(~%s)" % sig_expr
    if t == "unsigned":
        if k == "add1":
            return "(%s + %d'd1)" % (sig_expr, w)
        return "(~%s)" % sig_expr
    raise ValueError(t)


def _vhdl_fmt_write(var, t, w):
    """VHDL lines appending ' <canonical_token>' to line variable l."""
    if t == "sl":
        return "      write(l, string'(' ' & std_logic'image(%s)(2)));" % var
    if t == "bit":
        return "      write(l, string'(' ' & bit'image(%s)(2)));" % var
    if t == "bool":
        return "      if %s then write(l, string'(\" 1\")); else write(l, string'(\" 0\")); end if;" % var
    if t == "int":
        return "      write(l, string'(\" \") & integer'image(%s));" % var
    if t == "real":
        return "      write(l, string'(\" \") & integer'image(integer(%s * 4.0)));" % var
    if t in ("slv_down", "slv_asc", "bv_down", "bv_asc"):
        return "      write(l, string'(\" \") & to_string(%s));" % var
    if t in ("signed", "unsigned"):
        return "      write(l, string'(\" \") & to_string(std_logic_vector(%s)));" % var
    raise ValueError(t)


def _sv_fmt_spec_and_arg(var, t):
    if t in ("bit", "sl"):
        return "%b", var
    if t == "bool":
        return "%0d", "(%s ? 1 : 0)" % var
    if t == "int":
        return "%0d", var
    if t == "real":
        return "%0d", "$rtoi(%s * 4.0)" % var
    if t in ("bv_down", "bv_asc", "slv_down", "slv_asc", "signed", "unsigned"):
        return "%b", var
    raise ValueError(t)


def _vhdl_header():
    return [
        "library ieee;",
        "use ieee.std_logic_1164.all;",
        "use ieee.numeric_std.all;",
        "use std.textio.all;",
        "",
    ]


def _vhdl_sampler(mod_name, probes, cycles):
    """Emit VHDL sampler process printing FZM at T0_SAMPLE and each cycle."""
    o = []
    o.append("  fz_sample: process is")
    o.append("    variable l : line;")
    o.append("  begin")
    o.append("    wait for %d ps;" % T0_SAMPLE)
    o.append("    write(l, string'(\"FZM \") & integer'image(now / 1 ps) & string'(\" %s\"));" % mod_name)
    for var, t, w in probes:
        o.append(_vhdl_fmt_write(var, t, w))
    o.append("    writeline(output, l);")
    o.append("    wait for %d ps;" % (SAMPLE_OFF - T0_SAMPLE))
    o.append("    for c in 0 to %d loop" % cycles)
    o.append("      write(l, string'(\"FZM \") & integer'image(now / 1 ps) & string'(\" %s\"));" % mod_name)
    for var, t, w in probes:
        o.append(_vhdl_fmt_write(var, t, w))
    o.append("      writeline(output, l);")
    o.append("      wait for %d ps;" % PERIOD)
    o.append("    end loop;")
    o.append("    wait;")
    o.append("  end process;")
    return o


def _sv_sampler(mod_name, probes, cycles):
    fmts, args = [], []
    for var, t, _ in probes:
        f, a = _sv_fmt_spec_and_arg(var, t)
        fmts.append(f)
        args.append(a)
    fmt = "FZM %%0d %s %s" % (mod_name, " ".join(fmts))
    arg_s = ", ".join(args)
    return [
        "  integer fz_c;",
        "  initial begin",
        "    #%d;" % T0_SAMPLE,
        '    $display("%s", $time, %s);' % (fmt, arg_s),
        "    #%d;" % (SAMPLE_OFF - T0_SAMPLE),
        "    for (fz_c = 0; fz_c <= %d; fz_c = fz_c + 1) begin" % cycles,
        '      $display("%s", $time, %s);' % (fmt, arg_s),
        "      #%d;" % PERIOD,
        "    end",
        "  end",
    ]


def _emit_param_sv(pm):
    is_sv = pm["lang"] == "sv"
    dw_rhs = "W * 2" if pm["dw_expr"] == "mul2" else "W + 2"
    o = [
        "`timescale 1ps/1ps",
        "module %s #(" % pm["name"],
        "  parameter W = %d," % pm["w_def"],
        '  parameter MODE = "%s",' % pm["mode_def"],
        "  parameter DW = %s" % dw_rhs,
        ")(",
        "  input  [W-1:0] din,",
        "  output [W-1:0] dout,",
        "  output [W-1:0] unused_o,",
        "  output [7:0]   info_o",
        ");",
        "  assign dout = ~din;",
        "  assign unused_o = din;",
        '  assign info_o = (MODE == "%s") ? DW[7:0] : (DW[7:0] ^ 8\'h5A);' % pm["mode_def"],
        "endmodule",
        "",
    ]
    return "\n".join(o)


def _emit_param_vhdl(pm):
    dw_rhs = "W * 2" if pm["dw_expr"] == "mul2" else "W + 2"
    o = _vhdl_header() + [
        "entity %s is" % pm["name"],
        "  generic (",
        "    W    : integer := %d;" % pm["w_def"],
        '    MODE : string  := "%s";' % pm["mode_def"],
        "    DW   : integer := -1",
        "  );",
        "  port (",
        "    din      : in  std_logic_vector(W - 1 downto 0);",
        "    dout     : out std_logic_vector(W - 1 downto 0);",
        "    unused_o : out std_logic_vector(W - 1 downto 0);",
        "    info_o   : out std_logic_vector(7 downto 0)",
        "  );",
        "end entity;",
        "",
        "architecture rtl of %s is" % pm["name"],
        "  constant eff_dw : integer := %s;" % dw_rhs,
        "begin",
        "  dout <= not din;",
        "  unused_o <= din;",
        '  info_o <= std_logic_vector(to_unsigned(eff_dw, 8)) when MODE = "%s"' % pm["mode_def"],
        '            else (std_logic_vector(to_unsigned(eff_dw, 8)) xor x"5A");',
        "end architecture;",
        "",
    ]
    return "\n".join(o)


def _port_list_vhdl(case, is_leaf, use_esc):
    ports = ["clk : in std_logic"]
    if case["has_rst"]:
        ports.append("rst : in std_logic")
    for ch in case["channels"]:
        ts = _vhdl_type_str(ch["type"], ch["w"])
        zl = _vhdl_lit(ch["type"], ch["w"], _zero_val(ch["type"], ch["w"]))
        ports.append("%s : in %s := %s" % (_vhdl_id(ch["in_name"], use_esc and ch["in_esc"]), ts, zl))
        ports.append("%s : out %s := %s" % (_vhdl_id(ch["co_name"], use_esc and ch["co_esc"]), ts, zl))
        ports.append("%s : out %s := %s" % (ch["ro_name"], ts, zl))
    if case["has_inout"]:
        iw = case["inout_w"]
        ports.append("io_en : in std_logic")
        ports.append("io_drv : in %s" % ("std_logic" if iw == 1 else "std_logic_vector(%d downto 0)" % (iw - 1)))
        ports.append("io_bus : inout %s" % ("std_logic" if iw == 1 else "std_logic_vector(%d downto 0)" % (iw - 1)))
    return ports


def _emit_leaf_vhdl(case, name, use_esc):
    o = _vhdl_header()
    ports = _port_list_vhdl(case, True, use_esc)
    o.append("entity %s is" % name)
    o.append("  port (")
    o.append(";\n".join("    " + p for p in ports))
    o.append("  );")
    o.append("end entity;")
    o.append("")
    o.append("architecture rtl of %s is" % name)
    for ch in case["channels"]:
        o.append("  signal r_%d : %s := %s;" % (
            ch["idx"], _vhdl_type_str(ch["type"], ch["w"]),
            _vhdl_lit(ch["type"], ch["w"], _zero_val(ch["type"], ch["w"]))))
    o.append("begin")
    for ch in case["channels"]:
        in_id = _vhdl_id(ch["in_name"], use_esc and ch["in_esc"])
        co_id = _vhdl_id(ch["co_name"], use_esc and ch["co_esc"])
        o.append("  %s <= %s;" % (co_id, _vhdl_op_expr(ch, in_id)))
        o.append("  %s <= r_%d;" % (ch["ro_name"], ch["idx"]))
        edge_fn = "rising_edge(clk)" if ch["reg_edge"] == "pos" else "falling_edge(clk)"
        o.append("  p_reg_%d: process(clk) is begin" % ch["idx"])
        o.append("    if %s then" % edge_fn)
        if case["has_rst"]:
            o.append("      if rst = '1' then")
            o.append("        r_%d <= %s;" % (ch["idx"], _vhdl_lit(ch["type"], ch["w"], ch["rst_val"])))
            o.append("      else")
            o.append("        r_%d <= %s;" % (ch["idx"], _vhdl_op_expr(ch, in_id)))
            o.append("      end if;")
        else:
            o.append("      r_%d <= %s;" % (ch["idx"], _vhdl_op_expr(ch, in_id)))
        o.append("    end if;")
        o.append("  end process;")
    if case["has_inout"]:
        iw = case["inout_w"]
        zlit = "'Z'" if iw == 1 else '(others => \'Z\')'
        o.append("  io_bus <= io_drv when io_en = '1' else %s;" % zlit)
    o.append("end architecture;")
    o.append("")
    return "\n".join(o)


def _emit_leaf_sv(case, name, lang):
    is_sv = (lang == "sv")
    use_ac = is_sv and case["use_always_comb"]
    o = ["`timescale 1ps/1ps", ""]
    pdecl = ["  input wire clk"]
    if case["has_rst"]:
        pdecl.append("  input wire rst")
    for ch in case["channels"]:
        t, w = ch["type"], ch["w"]
        pdecl.append("  input %s%s" % (_sv_type_decl(t, w, is_sv, is_var=False, is_port=True, direction="in"), ch["in_name"]))
        pdecl.append("  output %s%s" % (_sv_type_decl(t, w, is_sv, is_var=use_ac, is_port=True, direction="out"), ch["co_name"]))
        pdecl.append("  output %s%s" % (_sv_type_decl(t, w, is_sv, is_var=True, is_port=True, direction="out"), ch["ro_name"]))
    if case["has_inout"]:
        iw = case["inout_w"]
        vr = "" if iw == 1 else "[%d:0] " % (iw - 1)
        pdecl.append("  input wire io_en")
        pdecl.append("  input wire %sio_drv" % vr)
        pdecl.append("  inout wire %sio_bus" % vr)
    o.append("module %s(" % name)
    o.append(",\n".join(pdecl))
    o.append(");")
    # Initialize registered outputs to zero matching VHDL
    o.append("  initial begin")
    for ch in case["channels"]:
        o.append("    %s = %s;" % (ch["ro_name"], _sv_lit(ch["type"], ch["w"], _zero_val(ch["type"], ch["w"]))))
    o.append("  end")
    for ch in case["channels"]:
        rhs = _sv_op_expr(ch, ch["in_name"])
        if use_ac:
            o.append("  always_comb %s = %s;" % (ch["co_name"], rhs))
        else:
            o.append("  assign %s = %s;" % (ch["co_name"], rhs))
        ev = "posedge clk" if ch["reg_edge"] == "pos" else "negedge clk"
        o.append("  always @(%s) if ($time > 0) begin" % ev)
        if case["has_rst"]:
            o.append("    if (rst) %s <= %s;" % (ch["ro_name"], _sv_lit(ch["type"], ch["w"], ch["rst_val"])))
            o.append("    else %s <= %s;" % (ch["ro_name"], rhs))
        else:
            o.append("    %s <= %s;" % (ch["ro_name"], rhs))
        o.append("  end")
    if case["has_inout"]:
        iw = case["inout_w"]
        zlit = "1'bz" if iw == 1 else "%d'b%s" % (iw, "z" * iw)
        o.append("  assign io_bus = io_en ? io_drv : %s;" % zlit)
    o.append("endmodule")
    o.append("")
    return "\n".join(o)


def _emit_mid_vhdl(case, name, child_name, child_is_vhdl, use_esc):
    o = _vhdl_header()
    ports = _port_list_vhdl(case, False, use_esc)
    o.append("entity %s is" % name)
    o.append("  port (")
    o.append(";\n".join("    " + p for p in ports))
    o.append("  );")
    o.append("end entity;")
    o.append("")
    o.append("architecture rtl of %s is" % name)
    # Component declaration for child
    cports = _port_list_vhdl(case, True, use_esc)
    o.append("  component %s is" % child_name)
    o.append("    port (")
    o.append(";\n".join("      " + p for p in cports))
    o.append("    );")
    o.append("  end component;")
    pt = set(case["passthru_idxs"])
    for ch in case["channels"]:
        if ch["idx"] not in pt:
            ts = _vhdl_type_str(ch["type"], ch["w"])
            zl = _vhdl_lit(ch["type"], ch["w"], _zero_val(ch["type"], ch["w"]))
            o.append("  signal c_co_%d : %s := %s;" % (ch["idx"], ts, zl))
            o.append("  signal c_ro_%d : %s := %s;" % (ch["idx"], ts, zl))
    o.append("begin")
    # Instantiate child
    maps = ["clk => clk"]
    if case["has_rst"]:
        maps.append("rst => rst")
    for ch in case["channels"]:
        in_id = _vhdl_id(ch["in_name"], use_esc and ch["in_esc"])
        co_id = _vhdl_id(ch["co_name"], use_esc and ch["co_esc"])
        maps.append("%s => %s" % (in_id, in_id))
        if ch["idx"] in pt:
            maps.append("%s => %s" % (co_id, co_id))
            maps.append("%s => %s" % (ch["ro_name"], ch["ro_name"]))
        else:
            maps.append("%s => c_co_%d" % (co_id, ch["idx"]))
            maps.append("%s => c_ro_%d" % (ch["ro_name"], ch["idx"]))
    if case["has_inout"]:
        maps += ["io_en => io_en", "io_drv => io_drv", "io_bus => io_bus"]
    o.append("  u_leaf: %s port map (%s);" % (child_name, ", ".join(maps)))
    for ch in case["channels"]:
        if ch["idx"] not in pt:
            co_id = _vhdl_id(ch["co_name"], use_esc and ch["co_esc"])
            o.append("  %s <= %s;" % (co_id, _vhdl_op_expr(ch, "c_co_%d" % ch["idx"], extra_shift=True)))
            o.append("  %s <= c_ro_%d;" % (ch["ro_name"], ch["idx"]))
    o.append("end architecture;")
    o.append("")
    return "\n".join(o)


def _emit_mid_sv(case, name, child_name, lang):
    is_sv = (lang == "sv")
    use_ac = is_sv and case["use_always_comb"]
    pt = set(case["passthru_idxs"])
    o = ["`timescale 1ps/1ps", ""]
    pdecl = ["  input wire clk"]
    if case["has_rst"]:
        pdecl.append("  input wire rst")
    for ch in case["channels"]:
        t, w = ch["type"], ch["w"]
        # Direct pass-through outputs must be wire/net (or logic in SV)
        co_var = use_ac and (ch["idx"] not in pt)
        pdecl.append("  input %s%s" % (_sv_type_decl(t, w, is_sv, is_var=False, is_port=True, direction="in"), ch["in_name"]))
        pdecl.append("  output %s%s" % (_sv_type_decl(t, w, is_sv, is_var=co_var, is_port=True, direction="out"), ch["co_name"]))
        pdecl.append("  output %s%s" % (_sv_type_decl(t, w, is_sv, is_var=False, is_port=True, direction="out"), ch["ro_name"]))
    if case["has_inout"]:
        iw = case["inout_w"]
        vr = "" if iw == 1 else "[%d:0] " % (iw - 1)
        pdecl.append("  input wire io_en")
        pdecl.append("  input wire %sio_drv" % vr)
        pdecl.append("  inout wire %sio_bus" % vr)
    o.append("module %s(" % name)
    o.append(",\n".join(pdecl))
    o.append(");")
    for ch in case["channels"]:
        if ch["idx"] not in pt:
            t, w = ch["type"], ch["w"]
            o.append("  %sc_co_%d;" % (_sv_type_decl(t, w, is_sv, is_var=False), ch["idx"]))
            o.append("  %sc_ro_%d;" % (_sv_type_decl(t, w, is_sv, is_var=False), ch["idx"]))
    maps = [".clk(clk)"]
    if case["has_rst"]:
        maps.append(".rst(rst)")
    for ch in case["channels"]:
        maps.append(".%s(%s)" % (ch["in_name"], ch["in_name"]))
        if ch["idx"] in pt:
            maps.append(".%s(%s)" % (ch["co_name"], ch["co_name"]))
            maps.append(".%s(%s)" % (ch["ro_name"], ch["ro_name"]))
        else:
            maps.append(".%s(c_co_%d)" % (ch["co_name"], ch["idx"]))
            maps.append(".%s(c_ro_%d)" % (ch["ro_name"], ch["idx"]))
    if case["has_inout"]:
        maps += [".io_en(io_en)", ".io_drv(io_drv)", ".io_bus(io_bus)"]
    o.append("  %s u_leaf(%s);" % (child_name, ", ".join(maps)))
    for ch in case["channels"]:
        if ch["idx"] not in pt:
            rhs = _sv_op_expr(ch, "c_co_%d" % ch["idx"], extra_shift=True)
            if use_ac:
                o.append("  always_comb %s = %s;" % (ch["co_name"], rhs))
            else:
                o.append("  assign %s = %s;" % (ch["co_name"], rhs))
            o.append("  assign %s = c_ro_%d;" % (ch["ro_name"], ch["idx"]))
    o.append("endmodule")
    o.append("")
    return "\n".join(o)


def _top_probes(case):
    probes = []
    for ch in case["channels"]:
        probes.append(("co_%d" % ch["idx"], ch["type"], ch["w"]))
        probes.append(("ro_%d" % ch["idx"], ch["type"], ch["w"]))
    if case["has_inout"]:
        iw = case["inout_w"]
        probes.append(("io_bus", "sl" if iw == 1 else "slv_down", iw))
    if case["param_mod"]:
        pm = case["param_mod"]
        probes.append(("q_pdef", "slv_down", pm["w_def"]))
        probes.append(("info_pdef", "slv_down", 8))
        probes.append(("q_povr", "slv_down", pm["w_ovr"]))
        probes.append(("info_povr", "slv_down", 8))
    return probes


def _emit_top_vhdl(case, name, child_name, use_esc, oracle=False):
    o = _vhdl_header()
    o.append("entity %s is" % name)
    o.append("end entity;")
    o.append("")
    o.append("architecture sim of %s is" % name)
    cports = _port_list_vhdl(case, len(case["langs"]) == 2, use_esc)
    o.append("  component %s is" % child_name)
    o.append("    port (")
    o.append(";\n".join("      " + p for p in cports))
    o.append("    );")
    o.append("  end component;")
    o.append("  signal clk : std_logic := '0';")
    if case["has_rst"]:
        o.append("  signal rst : std_logic := '1';")
    for ch in case["channels"]:
        ts = _vhdl_type_str(ch["type"], ch["w"])
        zl = _vhdl_lit(ch["type"], ch["w"], _zero_val(ch["type"], ch["w"]))
        o.append("  signal st_%d : %s := %s;" % (ch["idx"], ts, _vhdl_lit(ch["type"], ch["w"], ch["init"])))
        o.append("  signal co_%d : %s := %s;" % (ch["idx"], ts, zl))
        o.append("  signal ro_%d : %s := %s;" % (ch["idx"], ts, zl))
    if case["has_inout"]:
        iw = case["inout_w"]
        st = "std_logic" if iw == 1 else "std_logic_vector(%d downto 0)" % (iw - 1)
        zl = "'0'" if iw == 1 else '"%s"' % ("0" * iw)
        zz = "'Z'" if iw == 1 else '"%s"' % ("Z" * iw)
        o.append("  signal io_en_top : std_logic := '0';")
        o.append("  signal io_en_ch  : std_logic := '0';")
        o.append("  signal io_drv_top : %s := %s;" % (st, zl))
        o.append("  signal io_drv_ch  : %s := %s;" % (st, zl))
        o.append("  signal io_bus : %s := %s;" % (st, zz))
    if case["param_mod"]:
        pm = case["param_mod"]
        o.append('  signal st_pdef : std_logic_vector(%d downto 0) := "%s";' % (pm["w_def"] - 1, pm["init_def"]))
        o.append('  signal q_pdef  : std_logic_vector(%d downto 0) := "%s";' % (pm["w_def"] - 1, "0" * pm["w_def"]))
        o.append('  signal info_pdef : std_logic_vector(7 downto 0) := "00000000";')
        o.append('  signal st_povr : std_logic_vector(%d downto 0) := "%s";' % (pm["w_ovr"] - 1, pm["init_ovr"]))
        o.append('  signal q_povr  : std_logic_vector(%d downto 0) := "%s";' % (pm["w_ovr"] - 1, "0" * pm["w_ovr"]))
        o.append('  signal info_povr : std_logic_vector(7 downto 0) := "00000000";')
    o.append("  signal done : boolean := false;")
    o.append("begin")
    # Clock generator
    o.append("  clk_gen: process is begin")
    o.append("    while not done loop")
    o.append("      wait for %d ps;" % HALF)
    o.append("      clk <= not clk;")
    o.append("    end loop;")
    o.append("    wait;")
    o.append("  end process;")
    # Main child instance
    maps = ["clk => clk"]
    if case["has_rst"]:
        maps.append("rst => rst")
    for ch in case["channels"]:
        in_id = _vhdl_id(ch["in_name"], use_esc and ch["in_esc"])
        co_id = _vhdl_id(ch["co_name"], use_esc and ch["co_esc"])
        maps.append("%s => st_%d" % (in_id, ch["idx"]))
        maps.append("%s => co_%d" % (co_id, ch["idx"]))
        maps.append("%s => ro_%d" % (ch["ro_name"], ch["idx"]))
    if case["has_inout"]:
        maps += ["io_en => io_en_ch", "io_drv => io_drv_ch", "io_bus => io_bus"]
        iw = case["inout_w"]
        zlit = "'Z'" if iw == 1 else "(others => 'Z')"
        o.append("  io_bus <= io_drv_top when io_en_top = '1' else %s;" % zlit)
    o.append("  u_dut: %s port map (%s);" % (child_name, ", ".join(maps)))
    # Parameterized direct entity instantiations
    if case["param_mod"]:
        pm = case["param_mod"]
        o.append("  u_pdef: entity work.%s" % pm["name"])
        o.append("    port map (din => st_pdef, dout => q_pdef, unused_o => open, info_o => info_pdef);")
        gmap = ["W => %d" % pm["w_ovr"]]
        if pm["override_mode"]:
            gmap.append('MODE => "%s"' % pm["mode_ovr"])
        o.append("  u_povr: entity work.%s" % pm["name"])
        o.append("    generic map (%s)" % ", ".join(gmap))
        o.append("    port map (din => st_povr, dout => q_povr, unused_o => open, info_o => info_povr);")
    # Stimulus process
    ch_by_name = {"st_%d" % ch["idx"]: ch for ch in case["channels"]}
    o.append("  fz_stim: process is begin")
    now = 0
    for t, n, v in case["stim"]:
        if t > now:
            o.append("    wait for %d ps;" % (t - now))
            now = t
        if n == "rst":
            o.append("    rst <= '%s';" % v)
        elif n in ch_by_name:
            ch = ch_by_name[n]
            o.append("    %s <= %s;" % (n, _vhdl_lit(ch["type"], ch["w"], v)))
        elif n in ("st_pdef", "st_povr"):
            o.append('    %s <= "%s";' % (n, v))
        elif n == "io_ctl":
            sel, vtop, vch = v
            iw = case["inout_w"]
            lt = "'%s'" % vtop if iw == 1 else '"%s"' % vtop
            lc = "'%s'" % vch if iw == 1 else '"%s"' % vch
            o.append("    io_en_top <= '%d'; io_en_ch <= '%d'; io_drv_top <= %s; io_drv_ch <= %s;" % (
                1 if sel == 1 else 0, 1 if sel == 2 else 0, lt, lc))
    o.append("    wait for %d ps;" % (case["end_ps"] - now))
    o.append("    done <= true;")
    o.append('    report "FZ END";')
    o.append("    wait;")
    o.append("  end process;")
    # Sampler
    o += _vhdl_sampler(name, _top_probes(case), case["cycles"])
    o.append("end architecture;")
    o.append("")
    return "\n".join(o)


def _emit_top_sv(case, name, child_name):
    o = ["`timescale 1ps/1ps", ""]
    o.append("module %s;" % name)
    o.append("  logic clk = 1'b0;")
    if case["has_rst"]:
        o.append("  logic rst = 1'b1;")
    for ch in case["channels"]:
        t, w = ch["type"], ch["w"]
        o.append("  %sst_%d = %s;" % (_sv_type_decl(t, w, True, is_var=True), ch["idx"], _sv_lit(t, w, ch["init"])))
        o.append("  %sco_%d;" % (_sv_type_decl(t, w, True, is_var=False), ch["idx"]))
        o.append("  %sro_%d;" % (_sv_type_decl(t, w, True, is_var=False), ch["idx"]))
    if case["has_inout"]:
        iw = case["inout_w"]
        vr = "" if iw == 1 else "[%d:0] " % (iw - 1)
        zl = "1'b0" if iw == 1 else "%d'b%s" % (iw, "0" * iw)
        zlit = "1'bz" if iw == 1 else "%d'b%s" % (iw, "z" * iw)
        o.append("  logic io_en_top = 1'b0;")
        o.append("  logic io_en_ch  = 1'b0;")
        o.append("  logic %sio_drv_top = %s;" % (vr, zl))
        o.append("  logic %sio_drv_ch  = %s;" % (vr, zl))
        o.append("  wire %sio_bus;" % vr)
        o.append("  assign io_bus = io_en_top ? io_drv_top : %s;" % zlit)
    o.append("  always #%d clk = ~clk;" % HALF)
    maps = [".clk(clk)"]
    if case["has_rst"]:
        maps.append(".rst(rst)")
    for ch in case["channels"]:
        maps.append(".%s(st_%d)" % (ch["in_name"], ch["idx"]))
        maps.append(".%s(co_%d)" % (ch["co_name"], ch["idx"]))
        maps.append(".%s(ro_%d)" % (ch["ro_name"], ch["idx"]))
    if case["has_inout"]:
        maps += [".io_en(io_en_ch)", ".io_drv(io_drv_ch)", ".io_bus(io_bus)"]
    o.append("  %s u_dut(%s);" % (child_name, ", ".join(maps)))
    # Stimulus
    ch_by_name = {"st_%d" % ch["idx"]: ch for ch in case["channels"]}
    o.append("  initial begin")
    now = 0
    for t, n, v in case["stim"]:
        if t > now:
            o.append("    #%d;" % (t - now))
            now = t
        if n == "rst":
            o.append("    rst = 1'b%s;" % v)
        elif n in ch_by_name:
            ch = ch_by_name[n]
            o.append("    %s = %s;" % (n, _sv_lit(ch["type"], ch["w"], v)))
        elif n == "io_ctl":
            sel, vtop, vch = v
            iw = case["inout_w"]
            lt = "1'b%s" % vtop if iw == 1 else "%d'b%s" % (iw, vtop)
            lc = "1'b%s" % vch if iw == 1 else "%d'b%s" % (iw, vch)
            o.append("    io_en_top = 1'b%d; io_en_ch = 1'b%d; io_drv_top = %s; io_drv_ch = %s;" % (
                1 if sel == 1 else 0, 1 if sel == 2 else 0, lt, lc))
    o.append("    #%d;" % (case["end_ps"] - now))
    o.append('    $display("FZ END");')
    o.append("    $finish;")
    o.append("  end")
    o += _sv_sampler(name, _top_probes(case), case["cycles"])
    o.append("endmodule")
    o.append("")
    return "\n".join(o)


def _ext(lang):
    return ".vhd" if lang == "vhdl" else (".v" if lang == "v" else ".sv")


def render(case):
    """Return {filename: source_text} for both mixed design and pure-VHDL oracle."""
    langs = case["langs"]
    depth = len(langs)
    files = {}
    use_esc = (langs[0] == "vhdl")

    if case["param_mod"]:
        pm = case["param_mod"]
        files[pm["name"] + _ext(pm["lang"])] = _emit_param_sv(pm)
        files["or_" + pm["name"] + ".vhd"] = _emit_param_vhdl(pm)

    if depth == 2:
        # m1 = leaf, m0 = top
        l1, l0 = langs[1], langs[0]
        if l1 == "vhdl":
            files["m1.vhd"] = _emit_leaf_vhdl(case, "m1", use_esc)
        else:
            files["m1" + _ext(l1)] = _emit_leaf_sv(case, "m1", l1)
        files["or_m1.vhd"] = _emit_leaf_vhdl(case, "m1", use_esc)

        if l0 == "vhdl":
            files["m0.vhd"] = _emit_top_vhdl(case, "m0", "m1", use_esc)
        else:
            files["m0.sv"] = _emit_top_sv(case, "m0", "m1")
        files["or_m0.vhd"] = _emit_top_vhdl(case, "m0", "m1", use_esc, oracle=True)
    else:
        # m2 = leaf, m1 = mid, m0 = top
        l2, l1, l0 = langs[2], langs[1], langs[0]
        if l2 == "vhdl":
            files["m2.vhd"] = _emit_leaf_vhdl(case, "m2", use_esc)
        else:
            files["m2" + _ext(l2)] = _emit_leaf_sv(case, "m2", l2)
        files["or_m2.vhd"] = _emit_leaf_vhdl(case, "m2", use_esc)

        if l1 == "vhdl":
            files["m1.vhd"] = _emit_mid_vhdl(case, "m1", "m2", l2 == "vhdl", use_esc)
        else:
            files["m1" + _ext(l1)] = _emit_mid_sv(case, "m1", "m2", l1)
        files["or_m1.vhd"] = _emit_mid_vhdl(case, "m1", "m2", True, use_esc)

        if l0 == "vhdl":
            files["m0.vhd"] = _emit_top_vhdl(case, "m0", "m1", use_esc)
        else:
            files["m0.sv"] = _emit_top_sv(case, "m0", "m1")
        files["or_m0.vhd"] = _emit_top_vhdl(case, "m0", "m1", use_esc, oracle=True)

    return files


def mixed_files(case):
    langs = case["langs"]
    out = []
    if case["param_mod"]:
        pm = case["param_mod"]
        out.append(pm["name"] + _ext(pm["lang"]))
    for idx in range(len(langs) - 1, -1, -1):
        out.append("m%d%s" % (idx, _ext(langs[idx])))
    return out


def oracle_files(case):
    langs = case["langs"]
    out = []
    if case["param_mod"]:
        out.append("or_%s.vhd" % case["param_mod"]["name"])
    for idx in range(len(langs) - 1, -1, -1):
        out.append("or_m%d.vhd" % idx)
    return out


def probe_table(case):
    """[(mod, [(sig, idx, role, lang), ...])] matching _top_probes order."""
    probes = []
    top_lang = case["top_lang"]
    for var, t, _ in _top_probes(case):
        if var.startswith("co_"):
            role = "comb." + t
        elif var.startswith("ro_"):
            role = "reg." + t
        elif var == "io_bus":
            role = "inout." + t
        else:
            role = "param." + t
        probes.append((var, 0, role, top_lang))
    return [(case["top"], probes)]


def run_block(case):
    return {
        "lang": "mixed",
        "std": "2008",
        "tier": TIER,
        "oracle_lang": "vhdl",
        "sample_prefix": "FZM",
        "files": mixed_files(case),
        "oracle_files": oracle_files(case),
        "top": case["top"],
        "top_lang": case["top_lang"],
        "end_marker": "FZ END",
        "stop_time_ns": (case["end_ps"] + PERIOD) // 1000,
        "end_ps": case["end_ps"],
        "probes": probe_table(case),
        "features": case.get("features", []),
        "observe": {"vcd": False},
    }


def generate(seed):
    return GenM2(seed).generate()


def write_case(case, dest):
    os.makedirs(dest, exist_ok=True)
    for n, text in render(case).items():
        with open(os.path.join(dest, n), "w") as f:
            f.write(text)
    with open(os.path.join(dest, "case.json"), "w") as f:
        json.dump({"format": FORMAT, "run": run_block(case), "ir": case}, f,
                  indent=1, sort_keys=True)
    return dest
