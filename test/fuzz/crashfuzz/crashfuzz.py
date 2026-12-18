#!/usr/bin/env python3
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
"""crashfuzz: crash fuzzer for the nvc front ends (parse, sem, elab, lower).

Mutates VHDL and (System)Verilog sources of a seed corpus and feeds every
mutant to `nvc -a` and, when that succeeds, `nvc -e` for its top units.
Anything other than a clean exit or a clean diagnostic is recorded with a
stable signature.  See README.md.  Python 3, standard library only.
"""
import argparse, hashlib, json, os, random, re, shutil, signal, subprocess, sys, tempfile, time
from concurrent.futures import ThreadPoolExecutor

SV_EXT = (".sv", ".v", ".svh", ".vh")
VHDL_EXT = (".vhd", ".vhdl")

# ---------------------------------------------------------------- tokens

_SV_TOK = re.compile(r"""
  (?P<ws>\s+|//[^\n]*|/\*.*?\*/)
 |(?P<str>"(?:\\.|[^"\\\n])*")
 |(?P<num>(?:\d[\d_]*)?\s*'[sS]?[bBoOdDhH]\s*[0-9a-fA-FxXzZ?_]+|'[01xXzZ]\b
     |\d[\d_]*(?:\.\d[\d_]*)?(?:[eE][+-]?\d+)?(?:fs|ps|ns|us|ms|s)?\b)
 |(?P<id>[A-Za-z_][\w$]*|\$[\w$]+|`\w+|\\\S+)
 |(?P<op><<<=|>>>=|===|!==|==\?|!=\?|<<<|>>>|<<=|>>=|\|->|\|=>|<->|->>|\*\*|==|!=|<=|>=|&&|\|\||<<|>>|\+\+|--|\+=|-=|\*=|/=|%=|&=|\|=|\^=
     |::|->|\+:|-:|\#\#|'\{|@\*|~&|~\||~\^|\^~|.)
""", re.X | re.S)

_VHDL_TOK = re.compile(r"""
  (?P<ws>\s+|--[^\n]*|/\*.*?\*/)
 |(?P<str>[bBoOxXdD]?"(?:""|[^"\n])*")
 |(?P<num>\d[\d_]*\#[0-9a-fA-F_.]+\#(?:[eE][+-]?\d+)?|\d[\d_]*(?:\.\d[\d_]*)?(?:[eE][+-]?\d+)?|'[^'\n]'(?!\w))
 |(?P<id>[A-Za-z][\w]*|\\[^\\\n]+\\)
 |(?P<op>=>|:=|/=|<=|>=|\*\*|<>|<<|>>|\?\?|\?=|\?/=|\?<=|\?>=|\?<|\?>|.)
""", re.X | re.S)

SV_KW_SETS = [
    "always always_comb always_ff always_latch initial final",
    "wire reg logic bit int integer byte shortint longint real time string event tri wand wor supply0 supply1 uwire realtime chandle shortreal",
    "input output inout ref",
    "module interface program package class checker primitive",
    "endmodule endinterface endprogram endpackage endclass endchecker endprimitive endfunction endtask endgenerate endcase end",
    "function task", "begin fork", "end join join_any join_none",
    "if else while for foreach forever repeat do case casex casez unique priority unique0",
    "posedge negedge edge", "assign deassign force release", "parameter localparam typedef defparam genvar specparam",
    "signed unsigned", "static automatic virtual local protected const rand randc extern pure",
    "struct union enum packed", "assert assume cover restrict expect property sequence",
    "this super new null", "return break continue disable wait", "and or nand nor xor xnor not buf",
    "generate endgenerate", "import export", "inside dist with solve before constraint soft",
    "covergroup endgroup coverpoint cross bins illegal_bins ignore_bins", "var type void",
]
VHDL_KW_SETS = [
    "signal variable constant file shared", "in out inout buffer linkage", "to downto",
    "and or nand nor xor xnor not mod rem abs sll srl sla sra rol ror",
    "entity architecture package configuration context component body",
    "function procedure process block", "pure impure", "type subtype alias attribute",
    "if elsif else case when loop while for generate", "is of begin end then",
    "wait until on after transport inertial reject", "report assert severity",
    "array record range access protected units", "return exit next null",
    "library use all work others open", "generic port map", "new guarded register bus postponed unaffected",
    "force release view private default parameter", "select with", "label literal group disconnect",
]
SV_KW = sorted(set(" ".join(SV_KW_SETS).split()))
VHDL_KW = sorted(set(" ".join(VHDL_KW_SETS).split()))

SV_NUMS = """0 1 -1 2147483647 2147483648 4294967295 4294967296 18446744073709551616 99999999999999999999999999 'x 'z '0 '1
1'bx 1'bz 0'b0 0'd1 1'sb1 32'sh80000000 64'hFFFF_FFFF_FFFF_FFFF 65'h1_0000_0000_0000_0000 65536'h0 16777216'd1 4294967295'h1
4294967296'd0 128'hx 8'bzzzz_xxxx 'h7FFFFFFF 'sd0 -32'sd1 1e400 1.0e-400 0.0 1.5 1_0 3'b1?0 0.5ns 1s (1/0) (1%0) (-1) (1<<31)
(1<<32) (1<<63) (-2147483648) $bits(x) $clog2(0) 32'd0 2'b11 7 31 32 33 63 64 65 255 256 1024 65535 1048576""".split()
VHDL_NUMS = """0 1 -1 2147483647 2147483648 (-2147483648) 4294967296 9223372036854775807 9223372036854775808 99999999999999999999
16#FFFF_FFFF# 16#FFFF_FFFF_FFFF_FFFF_F# 2#1#e31 2#1#e63 2#1#e99 1e9 1e10 1e400 1.0e400 1.0e-400 0.0 1.5 16#1.8# 1_000 x"" x"ZX"
b"1_0" 7x"FF" 0d"9" 'X' 'Z' '1' '0' 'U' '-' (1/0) (1 mod 0) (2**31) (2**62) (-1) (1 ns) (0 fs) integer'high integer'low
natural'high (-1) 31 32 33 63 64 65 255 256 1024 65535 1048576""".split()

SV_SNIPPETS = """
wire [0:-1] zz_w;|logic [31:0] zz_mem [0:-1];|reg [1073741823:0] zz_big;|logic [-1:0] zz_n;|int zz_q [$];|int zz_a [string];
int zz_d [];|typedef struct packed { logic a; logic [3:0] b; } zz_st;|typedef enum { ZA, ZB = 3, ZC } zz_e;|typedef zz_fwd;
typedef union packed { logic [7:0] a; logic [7:0] b; } zz_u;|struct { int a; string s; } zz_us;|zz_st zz_sv = '{default: 0};
parameter zz_p = 1/0;|localparam [0:0] zz_lp = zz_lp;|parameter type zz_t = logic [zz_t:0];|localparam zz_s = "str" + 1;
function automatic int zz_f(int a); return zz_f(a); endfunction|function zz_g; zz_g = zz_g; endfunction|task zz_t1; zz_t1; endtask
function void zz_v(ref int a, input int b = zz_v); endfunction|assign zz_w = zz_w;|assign {zz_a, zz_b} = {2{1'bx}};|assign #(1:2:3) zz_w = 1;
always @* zz_r = zz_r + 1;|always_comb begin end|always_ff @(posedge zz_clk iff zz_en) zz_q <= #1 zz_d;|always @(zz_e) ;|initial #0 $finish;
initial begin : zz_blk int i; for (i = 0; ; ) break; end|initial fork join_none|initial zz_x = {<<8{zz_y}};|initial zz_x = {>>{zz_y}};
initial $display("%s %d %m %0t %p", zz_x);|initial $display(,,);|initial $readmemh("f", zz_x);|initial $cast(zz_x, zz_y);
initial zz_x[zz_x +: -1] = 0;|initial zz_x[1:2][3] = zz_x[2:1];|initial zz_o.zz_m().zz_n = null;|initial zz_x = zz_y'(zz_z);
initial zz_x = '{default: '{default: 0}};|initial zz_x = '{0, 1, 2}[1];|initial zz_x = {};|initial zz_x = {0{1'b1}};|initial zz_x = {-1{1'b1}};
initial zz_x = (zz_y inside {[1:0], 2, [3:$]});|initial zz_x = zz_y ? zz_z : ;|initial foreach (zz_x[i, j]) zz_x[i][j] = i;
initial case (zz_x) inside [0:1]: ; default: ; default: ; endcase|initial unique case (1) endcase|initial repeat (-1) ;|initial wait (0) ;
initial begin automatic zz_c o = new; o.randomize() with { a > 0; }; end|initial zz_x.zz_y.zz_z = super.new();|initial disable zz_blk;
initial assert (zz_x) else $error;|assert property (@(posedge zz_clk) zz_a |-> ##[1:$] zz_b);|initial -> zz_ev;|initial @(zz_ev or posedge zz_x);
class zz_c; rand int a; constraint k { a inside {[0:1]}; solve a before a; } function new(); endfunction endclass
class zz_c2 extends zz_c2; endclass|class zz_c3 #(type T = zz_c3) extends T; endclass|interface class zz_ic; pure virtual function void f(); endclass
covergroup zz_cg @(posedge zz_clk); coverpoint zz_x { bins b[] = {[0:$]}; } endgroup|generate if (1) begin : zz_g1 end else begin : zz_g1 end endgenerate
for (genvar zz_i = 0; zz_i < 2; zz_i = zz_i) begin end|genvar zz_gv; for (zz_gv = 0; zz_gv < -1; zz_gv++) begin : zz_l wire w; end
zz_mod #(.P(1), .P(2)) zz_inst (.*, .a(), .a(1));|zz_mod zz_arr [3:0] (zz_x);|zz_mod zz_i2 (zz_i2);|defparam zz_inst.P = zz_inst.P;
bind zz_mod zz_mod zz_b (.*);|import zz_pkg::*;|import "DPI-C" function int zz_dpi(input int a [], output string s);|export "DPI-C" function zz_f;
specify (a => b) = (1, 2); $setup(a, posedge b, 1); endspecify|primitive zz_udp (o, a); output o; input a; table 0 : 1; 1 : 0; endtable endprimitive
modport zz_mp (input a, output a);|clocking zz_cb @(posedge zz_clk); input #1 a; endclocking|let zz_let(a) = a + zz_let(a);|timeunit 1ns / 1fs;
wire zz_h = zz_top.zz_a.zz_b[3].zz_c;|wire zz_s2 = $unit::zz_x;|nettype real zz_nt;|alias zz_a = zz_b;|supply0 (strong1, weak0) zz_sp = 1;
and (zz_a, zz_b);|bufif1 #(1,2,3) zz_bf [3:0] (zz_a, zz_b, zz_c);|pullup (zz_a);|tran (zz_a, zz_a);|`define ZZ(a,b) a``b|`ZZ(1,|`include "zz.vh"
`ifdef ZZ|`endif|`else|`undef ZZ|`timescale 1ns/1ps|`default_nettype none|`line 0 "x" 3|`resetall|`pragma protect begin|`celldefine|`__FILE__
""".replace("\n", "|").split("|")
SV_EXPRS = """zz_x[zz_x] {zz_x, zz_x} {2{zz_x}} zz_x.zz_y zz_x::zz_y zz_x' (zz_x) $bits(zz_x) $size(zz_x,0) zz_f(zz_x,,) zz_x[0+:0] zz_x[$]
(zz_x?zz_x:zz_x) -zz_x !zz_x ~^zz_x &zz_x zz_x**zz_x zz_x<<<zz_x type(zz_x) zz_x.size() zz_x.name zz_x.find with (item>0) this null new
$random $ 1step zz_x.exists(0) zz_x[0][0][0] {<<{zz_x}} $signed(zz_x) $sformatf("%d") '{zz_x} $past(zz_x) $typename(zz_x) zz_x.triggered""".split()

VHDL_SNIPPETS = """
signal zz_s : bit_vector(0 to -1);|signal zz_b : bit_vector(integer'low to integer'high);|signal zz_i : integer range 1 to 0 := 0;
signal zz_r : real := 1.0 / 0.0;|signal zz_u : zz_undef;|signal zz_s : bit;|constant zz_c : integer := zz_c;|constant zz_d : integer;
constant zz_k : integer := 1 / 0;|constant zz_v : bit_vector := (others => '0');|constant zz_str : string(1 to 0) := "abc";
variable zz_v : integer := integer'high + 1;|shared variable zz_sv : integer;|file zz_f : text open read_mode is "zz";
type zz_t is range 1 to 0;|type zz_e is ('a', 'a', zz_e);|type zz_e2 is ();|type zz_a is array (natural range <>) of zz_a;
type zz_a2 is array (integer range <>, integer range <>) of bit;|type zz_r is record a : integer; a : bit; end record;
type zz_r2 is record a : zz_r2; end record;|type zz_acc is access zz_inc;|type zz_inc;|type zz_ft is file of zz_ft;
type zz_p is protected procedure p; end protected;|type zz_p is protected body end protected body;|type zz_ph is range 0 to 1 units a; b = 0 a; end units;
subtype zz_st is integer range zz_st'low to 3;|subtype zz_s2 is bit_vector(3 downto 0)(1 downto 0);|subtype zz_res is resolved bit;
alias zz_al is zz_al;|alias zz_al2 : bit_vector(0 to 0) is zz_s(1 to 0);|alias zz_op is "+" [integer, integer return integer];
attribute zz_at : string;|attribute zz_at of zz_s : signal is 1;|attribute zz_at of all : entity is "x";
function zz_f (x : integer) return integer is begin return zz_f(x); end function;|function zz_g return integer is begin end function;
function "+" (a, b : bit) return bit;|procedure zz_p (signal s : out bit; x : in integer := zz_p) is begin s <= '0'; end procedure;
impure function zz_h return zz_undef;|function zz_gen generic (type t) (x : t) return t is begin return x; end function;
component zz_comp is generic (g : integer := g); port (p : in bit := p); end component;|for all : zz_comp use entity work.zz_ent(zz_arch);
zz_u1 : entity work.zz_ent generic map (1, g => 2) port map (open, a => a, a => b);|zz_u2 : zz_comp port map (a(0) => zz_s, a(0) => zz_s);
zz_u3 : component zz_u3;|zz_u4 : configuration work.zz_cfg;|zz_b1 : block (zz_s = '1') is begin zz_s <= guarded '0'; end block;
zz_g1 : for i in 1 to 0 generate begin end generate;|zz_g2 : if zz_c > 0 generate signal q : bit; begin end generate;|zz_g3 : for i in zz_s'range generate end generate;
zz_g4 : case zz_c generate when 1 => when others => end generate;|zz_s <= zz_s;|zz_s <= transport '1' after -1 ns;|zz_s <= '1' after 1 ns, '0' after 1 ns;
zz_s <= (others => zz_s);|zz_s <= << signal .zz_top.zz_x : bit >>;|zz_s <= << signal ^.^.^.zz_x : zz_undef >>;|(zz_a, zz_b) <= zz_c;
with zz_s select zz_s <= '1' when '0', '0' when '0';|zz_s <= '1' when zz_s else unaffected;|zz_s <= force '1';|zz_s <= release;
process begin end process;|process (all) begin zz_s <= not zz_s; end process;|process (zz_s) begin wait; end process;|postponed process is begin wait on zz_s until zz_s = '1' for -1 ns; end process;
zz_x := zz_x'length;|zz_x := zz_x(zz_x'range);|zz_x := zz_x(1 to 0)(0);|zz_x := (1 => 1, 1 => 2, others => <>);|zz_x := (1 to 0 => 0);
zz_x := new zz_t'(others => '0');|zz_x := zz_t'(zz_x);|zz_x := zz_x.all.all;|zz_x := zz_x'image(zz_x)'length;|zz_x := zz_f'subtype'high;
zz_x := zz_e'val(-1);|zz_x := zz_e'pos(zz_e'succ(zz_e'high));|zz_x := "abc" & 'd' & zz_x & "";|zz_x := zz_x ** (-1);|zz_x := ?? zz_x;
assert false report zz_x'instance_name & zz_x'path_name severity zz_x;|report integer'image(integer'value("x"));|deallocate(zz_x);
for i in zz_x'reverse_range loop exit when i; next zz_l; end loop;|while true loop end loop;|case zz_x is when 1 to 0 => null; when others => null; when others => null; end case;
case zz_x is end case;|if zz_x then elsif zz_x then else end if;|return;|return zz_x;|null;|wait for 0 fs;|zz_l : loop exit zz_l; end loop zz_m;
zz_p(zz_x => open);|zz_p(zz_x, zz_x => zz_x);|zz_s'transaction'delayed(1 ns)'stable;|library zz_lib;|use zz_lib.all;|use work.zz_pkg.all;
use work.all.all;|context zz_ctx is library ieee; end context;|context work.zz_ctx;|library ieee; use ieee.std_logic_1164.all; use ieee.numeric_std.all;
package zz_pk is generic (type t; function f (x : t) return t is <>); end package;|package zz_pi is new work.zz_pk generic map (t => zz_pi);
package zz_np is new zz_np;|entity zz_ent is generic (type t); port (signal p : inout t bus); begin assert p; end entity;
architecture zz_arch of zz_ent is begin end architecture;|configuration zz_cfg of zz_ent is for zz_arch for all : zz_comp end for; end for; end configuration;
group zz_gt is (signal <>);|disconnect zz_s : bit after 1 ns;|view zz_vw of zz_r is a : in; end view;|generic (zz_g : integer := zz_g);|port (zz_p : view zz_vw);
`if TOOL_NAME = "x" then|`end if|`error "x"|`protect begin
""".replace("\n", "|").split("|")
VHDL_EXPRS = """zz_x(zz_x) zz_x'range zz_x'length zz_x'image(zz_x) zz_x.all zz_x.zz_y (zz_x) (others=>zz_x) zz_x'(zz_x) zz_x(1 to 0)
zz_x'high zz_x'event zz_x'base'low -zz_x not zz_x abs zz_x zz_x**zz_x zz_x&zz_x work.zz_x null open <> zz_x'subtype zz_x'element
(zz_x,zz_x) zz_x'succ(zz_x) zz_x'last_value zz_x'driving_value zz_x'simple_name new zz_x zz_f(zz_x=>zz_x) "+"(zz_x,zz_x)""".split()
SV_SPECIAL = "this super new null $unit $root std logic int string event type void local process mailbox semaphore i a clk".split()
VHDL_SPECIAL = "integer std_logic bit boolean work std ieee all others open now true resolved string character time i a clk".split()

SV_PAIRS = [("module", "endmodule"), ("function", "endfunction"), ("task", "endtask"), ("class", "endclass"),
            ("package", "endpackage"), ("interface", "endinterface"), ("generate", "endgenerate"), ("case", "endcase"),
            ("begin", "end"), ("covergroup", "endgroup"), ("property", "endproperty"), ("sequence", "endsequence"),
            ("fork", "join"), ("specify", "endspecify"), ("primitive", "endprimitive"), ("program", "endprogram"),
            ("clocking", "endclocking"), ("table", "endtable"), ("(", ")"), ("[", "]"), ("{", "}")]
VHDL_OPEN = ("process entity architecture package function procedure component block case if loop record generate "
             "protected configuration units").split()


class Src:
    """a tokenised source: toks = all tokens (text), sig = indices of the significant (non-blank, non-comment) ones"""

    def __init__(self, text, vhdl):
        self.vhdl = vhdl
        self.toks, self.kind = [], []
        for m in (_VHDL_TOK if vhdl else _SV_TOK).finditer(text):
            self.toks.append(m.group(0))
            self.kind.append(m.lastgroup)
        self.sig = [i for i, k in enumerate(self.kind) if k != "ws"]

    def text(self):
        return "".join(self.toks)

    def low(self, i):
        t = self.toks[i]
        return t.lower() if self.vhdl else t

    def of_kind(self, k):
        return [i for i in self.sig if self.kind[i] == k]

    def idents(self):
        kw = VHDL_KW if self.vhdl else SV_KW
        return [i for i in self.sig if self.kind[i] == "id" and self.low(i) not in kw and self.toks[i][0] not in "`$"]

    def regions(self):
        """(first, last) significant-token positions (indices into sig) of bracketed constructs; approximate on purpose"""
        out, n = [], len(self.sig)
        lows = [self.low(i) for i in self.sig]
        if self.vhdl:
            for p, t in enumerate(lows):
                if t in VHDL_OPEN and (p == 0 or lows[p - 1] != "end"):
                    for q in range(p + 1, n - 1):
                        if lows[q] == "end" and (lows[q + 1] == t or t in ("entity", "architecture", "package", "function",
                                                                             "procedure", "configuration", "component")):
                            e = q
                            while e < n - 1 and lows[e] != ";":
                                e += 1
                            out.append((p, e))
                            break
        else:
            for a, b in SV_PAIRS:
                st = []
                for p, t in enumerate(lows):
                    if t == a:
                        st.append(p)
                    elif (t == b or (b == "join" and t in ("join_any", "join_none"))) and st:
                        out.append((st.pop(), p))
        last = -1  # statements: from one ';' to the next
        for p, t in enumerate(lows):
            if t == ";":
                if p - last > 1:
                    out.append((last + 1, p))
                last = p
        return out

    def span(self, a, b):
        """text of significant tokens a..b (positions in sig) with the trivia between them"""
        return "".join(self.toks[self.sig[a]:self.sig[b] + 1])


# ---------------------------------------------------------------- mutators
# Each takes (src, rng, ctx) and returns new text or None when it does not apply.  ctx.donor() gives another Src.

def m_delete(s, r, c):
    n = len(s.sig)
    a = r.randrange(n)
    b = min(n - 1, a + (0 if r.random() < 0.6 else r.randrange(1, 8)))
    t = list(s.toks)
    for p in range(a, b + 1):
        t[s.sig[p]] = ""
    return "".join(t)


def m_dup(s, r, c):
    n = len(s.sig)
    a = r.randrange(n)
    b = min(n - 1, a + (0 if r.random() < 0.5 else r.randrange(1, 8)))
    piece = s.span(a, b)
    t = list(s.toks)
    at = s.sig[a if r.random() < 0.7 else r.randrange(n)]
    t[at] = piece + " " + t[at]
    return "".join(t)


def m_swap(s, r, c):
    n = len(s.sig)
    if n < 2:
        return None
    a = r.randrange(n)
    b = min(n - 1, a + 1) if r.random() < 0.5 else r.randrange(n)
    t = list(s.toks)
    t[s.sig[a]], t[s.sig[b]] = t[s.sig[b]], t[s.sig[a]]
    return "".join(t)


def m_keyword(s, r, c):
    sets = VHDL_KW_SETS if s.vhdl else SV_KW_SETS
    kws = VHDL_KW if s.vhdl else SV_KW
    cand = [i for i in s.sig if s.low(i) in kws]
    if not cand:
        return None
    i = r.choice(cand)
    sib = [x for g in sets if s.low(i) in g.split() for x in g.split() if x != s.low(i)]
    t = list(s.toks)
    t[i] = r.choice(sib) if sib and r.random() < 0.7 else r.choice(kws)
    return "".join(t)


def m_truncate(s, r, c):
    n = len(s.sig)
    if n < 2:
        return None
    k = r.randrange(1, n)
    return "".join(s.toks[:s.sig[k]]) + ("\n" if r.random() < 0.8 else "")


def m_cutout(s, r, c):
    """drop a long run of tokens from the middle (a truncation that keeps the tail)"""
    n = len(s.sig)
    if n < 4:
        return None
    a = r.randrange(n - 1)
    b = r.randrange(a + 1, n)
    return "".join(s.toks[:s.sig[a]]) + " " + "".join(s.toks[s.sig[b]:])


def m_rename(s, r, c):
    ids = s.idents()
    if not ids:
        return None
    t = list(s.toks)
    i = r.choice(ids)
    name = s.low(i)
    same = [j for j in ids if s.low(j) == name]
    other = r.choice(ids)
    how = r.randrange(5)
    if how == 0:      # one use now names something else in the file
        t[i] = s.toks[other]
    elif how == 1:    # every occurrence but one gets a fresh name: an undefined name or a use before/without a declaration
        keep = r.choice(same)
        for j in same:
            if j != keep:
                t[j] = "zz_ren"
    elif how == 2:    # two names become one: redeclaration and shadowing
        for j in ids:
            if s.low(j) == s.low(other):
                t[j] = s.toks[i]
    elif how == 3:    # a name with a predefined meaning
        new = r.choice(VHDL_SPECIAL if s.vhdl else SV_SPECIAL)
        for j in (same if r.random() < 0.5 else [i]):
            t[j] = new
    else:             # only the first occurrence (usually the declaration) is renamed
        t[same[0]] = "zz_decl"
    return "".join(t)


def m_number(s, r, c):
    nums = s.of_kind("num")
    if not nums:
        return None
    t = list(s.toks)
    for i in r.sample(nums, min(len(nums), 1 if r.random() < 0.7 else 3)):
        t[i] = " " + r.choice(VHDL_NUMS if s.vhdl else SV_NUMS) + " "
    return "".join(t)


def m_range(s, r, c):
    """swap, zero, negate or blow up the bounds of a range"""
    lows = [s.low(i) for i in s.sig]
    sep = ("to", "downto") if s.vhdl else (":", "+:", "-:")
    cand = [p for p, t in enumerate(lows) if t in sep and 0 < p < len(lows) - 1]
    if not cand:
        return None
    p = r.choice(cand)
    t = list(s.toks)
    a, b = s.sig[p - 1], s.sig[p + 1]
    how = r.randrange(6)
    big = "2147483647" if s.vhdl else "1073741824"
    if how == 0:
        t[a], t[b] = t[b], t[a]
    elif how == 1:
        t[a] = t[b] = "0"
    elif how == 2:
        t[b if r.random() < 0.5 else a] = "(-1)"
    elif how == 3:
        t[a if r.random() < 0.5 else b] = big
    elif how == 4 and s.vhdl:
        t[s.sig[p]] = "downto" if lows[p] == "to" else "to"
    else:
        t[a if r.random() < 0.5 else b] = r.choice(VHDL_NUMS if s.vhdl else SV_NUMS)
    return "".join(t)


def _insert_point(s, r):
    """a token index to insert before: mostly statement/declaration boundaries, sometimes anywhere"""
    after = (";", "begin", "is", "then", "loop", "generate") if s.vhdl else (";", "begin", "end", ")", "endfunction", "endtask")
    cand = [p + 1 for p, i in enumerate(s.sig[:-1]) if s.low(i) in after]
    if cand and r.random() < 0.8:
        return s.sig[r.choice(cand)]
    return s.sig[r.randrange(len(s.sig))]


def m_snippet(s, r, c):
    t = list(s.toks)
    if r.random() < 0.3:    # an expression in place of an operand
        ops = s.idents() + s.of_kind("num")
        if not ops:
            return None
        i = r.choice(ops)
        e = r.choice(VHDL_EXPRS if s.vhdl else SV_EXPRS)
        t[i] = " " + e.replace("zz_x", s.toks[i] if r.random() < 0.7 else "zz_x") + " "
        return "".join(t)
    snip = r.choice([x for x in (VHDL_SNIPPETS if s.vhdl else SV_SNIPPETS) if x.strip()])
    ids = s.idents()
    if ids:               # tie the snippet to names of the file
        for ph in set(re.findall(r"zz_\w+", snip)):
            if r.random() < 0.5:
                snip = re.sub(r"\b%s\b" % ph, lambda m: s.toks[r.choice(ids)], snip, count=1 if r.random() < 0.5 else 0)
    at = _insert_point(s, r)
    nl = "\n" if snip.startswith("`") else " "
    t[at] = nl + snip + nl + t[at]
    return "".join(t)


def m_splice(s, r, c):
    """put a construct of another file (or of this one) into a different context, or in place of a construct here"""
    d = c.donor(s.vhdl) if r.random() < 0.75 else s
    regs = d.regions() if d else []
    if not regs:
        return None
    a, b = r.choice(regs)
    piece = d.span(a, b)
    if len(piece) > 4000:
        return None
    t = list(s.toks)
    mine = s.regions()
    if mine and r.random() < 0.35:
        x, y = r.choice(mine)
        if d is s and r.random() < 0.5:     # exchange two constructs of this file
            if y < a or b < x:
                lo, hi = sorted([(x, y), (a, b)])
                return ("".join(t[:s.sig[lo[0]]]) + s.span(*hi) + "".join(t[s.sig[lo[1]] + 1:s.sig[hi[0]]]) + s.span(*lo)
                        + "".join(t[s.sig[hi[1]] + 1:]))
        for p in range(x, y + 1):
            t[s.sig[p]] = ""
        t[s.sig[x]] = " " + piece + " "
        return "".join(t)
    at = _insert_point(s, r)
    t[at] = " " + piece + "\n" + t[at]
    return "".join(t)


def m_bracket(s, r, c):
    opens = ("(", "[", "begin", "is", "then", "{", "generate", "loop")
    closes = (")", "]", "end", ";", "}", "endmodule", "endcase", "endfunction")
    t = list(s.toks)
    cand = [i for i in s.sig if s.low(i) in opens + closes]
    if cand and r.random() < 0.6:
        i = r.choice(cand)
        t[i] = "" if r.random() < 0.6 else t[i] + " " + t[i]
    else:
        i = s.sig[r.randrange(len(s.sig))]
        t[i] = r.choice(opens + closes) + " " + t[i]
    return "".join(t)


def m_nest(s, r, c):
    """deep nesting of one operand or construct: recursion limits of the parser and of the tree walks"""
    t = list(s.toks)
    n = r.choice([50, 400, 3000, 20000])
    ops = s.idents() + s.of_kind("num")
    if not ops:
        return None
    i = r.choice(ops)
    how = r.randrange(4)
    if how == 0:
        t[i] = "(" * n + t[i] + ")" * n
    elif how == 1:
        op = r.choice(["+", "&", "-", "*", "and" if s.vhdl else "&&"])
        t[i] = (t[i] + " " + op + " ") * n + t[i]
    elif how == 2:
        t[i] = ("not " if s.vhdl else "~") * n + t[i]
    else:
        at = _insert_point(s, r)
        if s.vhdl:
            t[at] = "if true then " * min(n, 3000) + "null; " + "end if; " * min(n, 3000) + t[at]
        else:
            t[at] = "begin " * min(n, 3000) + "end " * min(n, 3000) + t[at]
    return "".join(t)


MUTATORS = [(m_delete, 12), (m_dup, 8), (m_swap, 8), (m_keyword, 12), (m_truncate, 6), (m_cutout, 4), (m_rename, 14),
            (m_number, 10), (m_range, 8), (m_snippet, 16), (m_splice, 16), (m_bracket, 6), (m_nest, 1)]


class Corpus:
    def __init__(self, root):
        self.files = {False: [], True: []}
        for sub, vhdl in (("sv", False), ("vhdl", True)):
            d = os.path.join(root, sub)
            if os.path.isdir(d):
                self.files[vhdl] = sorted(os.path.join(d, f) for f in os.listdir(d))
        self.all = self.files[False] + self.files[True]
        if not self.all:
            sys.exit("crashfuzz: empty corpus (need <corpus>/sv and/or <corpus>/vhdl, see the corpus subcommand)")
        self.cache = {}

    def src(self, path):
        s = self.cache.get(path)
        if s is None:
            with open(path, encoding="latin-1") as f:
                s = Src(f.read(), path.endswith(VHDL_EXT))
            if len(self.cache) > 4000:
                self.cache.clear()
            self.cache[path] = s
        return s


class Ctx:
    def __init__(self, corpus, rng):
        self.corpus, self.rng = corpus, rng

    def donor(self, vhdl):
        fs = self.corpus.files[vhdl]
        return self.corpus.src(self.rng.choice(fs)) if fs else None


def mutant(corpus, seed, lang=None):
    """seed -> (file name, text, list of mutator names); the same corpus and seed always give the same bytes"""
    r = random.Random(seed * 2654435761 + 12345)
    pool = corpus.all if lang is None else corpus.files[lang == "vhdl"]
    path = pool[r.randrange(len(pool))]
    s = corpus.src(path)
    ctx = Ctx(corpus, r)
    k = 1 + (r.random() < 0.5) + (r.random() < 0.3) + (r.random() < 0.2)
    names, tot = [], sum(w for _, w in MUTATORS)
    for _ in range(k):
        if not s.sig:
            break
        x, f = r.randrange(tot), None
        for f, w in MUTATORS:
            x -= w
            if x < 0:
                break
        new = f(s, r, ctx)
        if new is not None:
            names.append(f.__name__[2:])
            s = Src(new, s.vhdl)
    return ("m.vhd" if s.vhdl else "m.sv"), s.text(), names, path


# ---------------------------------------------------------------- running nvc and reading the result

SKIP_FRAMES = re.compile(r"^(fatal_trace|show_stacktrace|print_fatal_signal|signal_handler|bt_sighandler|abort|raise|"
                         r"__assert_fail\w*|__GI_\w+|__pthread_kill\w*|pthread_kill\w*|__restore_rt|_start|__libc_start\w*|"
                         r"__interceptor_\w+|__asan\w*|__sanitizer\w*|__ubsan\w*|should_not_reach_here|check_cast|"
                         r"diag_\w+|vfatal\w*|fatal\w*|error_at|__stack_chk_fail|memcpy|memset|memmove|strlen|strcmp|free|malloc|"
                         r"_ZN\d+__(?:asan|sanitizer|interception)\w*|__memcpy_\w+|_+strto\w+|_+interceptor_\w+|printf_common\S*|vsnprintf|"
                         r"StrtolFixAndCheck\S*|strtol|atoi|calloc|realloc|x[mc]alloc\w*|xrealloc\w*|jit_abort\w*|\?\?|main|nvc_main|process_command|"
                         r"object_lookup_failed|tree_assert_\w+|imask_assert\w*)$")
_SUFFIX = re.compile(r"(?:\.(?:cold|part|constprop|isra|lto_priv)(?:\.\d+)?)+$")
_NVC_FRAME = re.compile(r"^\[0x[0-9a-f]+\] (?:\(\S+\) )?(?:(\S+):(\d+) )?(\S+)?")
_ASAN_FRAME = re.compile(r"^\s+#(\d+) 0x[0-9a-f]+ in (\S+)(?: (\S+))?")
_ANSI = re.compile(r"\x1b\[[0-9;]*m")
MEM_PAT = re.compile(r"hard rss limit|memory exhausted|out of memory|allocator is out of memory|exceeds maximum supported size|"
                     r"array size overflow|allocation-size-too-big|failed to allocate|cannot allocate memory", re.I)


def frames(err):
    """function names of the first stack trace in the output, innermost first (with file:line when known)"""
    out, seen_asan = [], False
    for l in err.splitlines():
        m = _ASAN_FRAME.match(l)
        if m:
            if m.group(1) == "0" and seen_asan:
                break            # only the first ASan stack (the faulting one)
            seen_asan = True
            out.append((m.group(2), (m.group(3) or "").rsplit("/", 1)[-1]))
            continue
        if seen_asan:
            continue
        m = _NVC_FRAME.match(l)
        if m and (m.group(3) or m.group(1)):
            out.append((m.group(3) or "?", "%s:%s" % (os.path.basename(m.group(1)), m.group(2)) if m.group(1) else ""))
    return out


def norm_msg(m):
    m = re.sub(r"0x[0-9a-fA-F]+", "H", m)
    m = re.sub(r"'[^']*'|\"[^\"]*\"|`[^']*'", "'X'", m)
    return re.sub(r"\d+", "N", m).strip()[:160]


def classify(rc, err, timed_out):
    """None for a clean result, else (kind, signature).  kind: hang, mem, asan, ubsan, assert, fatal, signal"""
    err = _ANSI.sub("", err)
    fr = [f for f in (_SUFFIX.sub("", f) for f, _ in frames(err)) if not SKIP_FRAMES.match(f) and "/" not in f]
    top, prev = [], None
    for f in fr:                 # distinct consecutive frames: recursion collapses to one frame
        if f != prev and f not in top:
            top.append(f)
        prev = f
        if len(top) == 2:
            break
    stack = " < ".join(top) if top else "?"
    if timed_out:
        return "hang", "hang @ " + stack
    m = re.search(r"ERROR: (?:Address|Leak|Undefined\w*)Sanitizer: (\S+)", err)
    if m and m.group(1) not in ("allocation-size-too-big", "out-of-memory", "requested") and not re.search("hard rss limit", err):
        return "asan", "asan %s @ %s" % (m.group(1), stack)
    if MEM_PAT.search(err) and (rc != 0 or top) and not (re.search(r"-H option", err) and not top):
        return "mem", "mem @ " + stack
    m = re.search(r": ([\w./-]+):\d+: (\S+): Assertion [`'](.*)' failed", err)
    if m:
        return "assert", "assert %s %s: %s @ %s" % (os.path.basename(m.group(1)), m.group(2), m.group(3)[:120], stack)
    m = re.search(r"runtime error: (.*)", err)
    if m:
        return "ubsan", "ubsan %s @ %s" % (norm_msg(m.group(1)), stack)
    m = re.search(r"\*\*\* Caught signal \d+ \((\w+)", err)
    if m:
        return "signal", "%s @ %s" % (m.group(1), stack)
    if top or re.search(r"^(?:\*\* )?Fatal:.*internal error|^Please report this bug at", err, re.M | re.I):
        fm = re.search(r"^(?:\*\* )?Fatal: (.*)", err, re.M | re.I)
        return "fatal", "fatal %s @ %s" % (norm_msg(fm.group(1)) if fm else "?", stack)
    if rc < 0 or rc >= 128:
        n = -rc if rc < 0 else rc - 128
        return "signal", "signal %d @ %s" % (n, stack)
    return None


def run_cmd(cmd, cwd, timeout, rss_mb):
    """-> (rc, output, timed_out); on a timeout the process gets SIGABRT first so that it prints where it is"""
    env = dict(os.environ)
    env["ASAN_OPTIONS"] = ("detect_leaks=0:abort_on_error=0:handle_abort=0:allocator_may_return_null=0:"
                           "hard_rss_limit_mb=%d:detect_stack_use_after_return=0" % rss_mb)
    env["NVC_COLORS"] = "never"
    with tempfile.TemporaryFile(dir=cwd) as out:
        p = subprocess.Popen(cmd, cwd=cwd, stdout=out, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, env=env,
                             start_new_session=True)
        to = False
        try:
            p.wait(timeout)
        except subprocess.TimeoutExpired:
            to = True
            try:
                os.killpg(p.pid, signal.SIGABRT)
                p.wait(10)
            except (subprocess.TimeoutExpired, ProcessLookupError):
                pass
            try:
                os.killpg(p.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            p.wait()
        size = out.tell()
        out.seek(0)
        data = out.read(200000)
        if size > 400000:       # keep head and tail of very long output
            out.seek(size - 200000)
            data += b"\n...\n" + out.read()
        else:
            data += out.read()
    return p.returncode, data.decode("latin-1"), to


def tops_of(text, vhdl):
    """names to elaborate: VHDL entities and configurations, Verilog modules/programs nobody instantiates"""
    if vhdl:
        names = re.findall(r"(?im)^\s*(?:entity|configuration)\s+(\w+)\s+(?:is|of)\b", text)
    else:
        names = [n for n in re.findall(r"(?m)^\s*(?:module|program|interface)\s+(?:automatic\s+|static\s+)?(\w+)", text)
                 if not re.search(r"\b%s\s+(?:#\s*\(|\w+\s*[(\[;])" % re.escape(n), text)]
    out = []
    for n in names:
        if n not in out:
            out.append(n)
    return out[-3:]


class Runner:
    def __init__(self, nvc, timeout=30, rss_mb=2048, std=None, run=False):
        self.nvc, self.timeout, self.rss, self.std, self.run = nvc, timeout, rss_mb, std, run
        # A small simulation heap: under ASan the default one costs more than 1 GB of shadow memory per process.
        # An uninstalled build needs the path of its own libraries.
        self.execs = {}          # nvc commands run, by stage (a, e, r)
        self.opts = ["-H", "64m"]
        lib = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(nvc))), "lib")
        if os.path.isdir(os.path.join(lib, "std")):
            self.opts += ["-L", lib]

    def check(self, name, text, work, std=None):
        """analyse (and elaborate) one input in the scratch directory `work` -> None or (kind, sig, stage, cmd, output)"""
        shutil.rmtree(work, ignore_errors=True)
        os.makedirs(work)
        with open(os.path.join(work, name), "w", encoding="latin-1") as f:
            f.write(text)
        vhdl = name.endswith(VHDL_EXT)
        base = [self.nvc] + self.opts + (["--std=" + (std or self.std or "2008")] if vhdl else []) + ["--work=work"]
        steps = [("a", base + ["-a", name])]
        res = None
        for stage, cmd in steps:
            rc, out, to = run_cmd(cmd, work, self.timeout, self.rss)
            self.execs[stage] = self.execs.get(stage, 0) + 1
            c = classify(rc, out, to)
            if c:
                res = (c[0], c[1], stage, cmd, out)
                break
            if stage == "a":
                if rc != 0:
                    break
                for t in tops_of(text, vhdl):
                    steps.append(("e", base + ["-e", t]))
                    if self.run:
                        steps.append(("r", base + ["-r", t, "--stop-time=100ns", "--stop-delta=1000"]))
        shutil.rmtree(work, ignore_errors=True)
        return res


def _clip(out):
    """head and tail of a long output: the message and the first stack are at the start, the last stack at the end"""
    return out if len(out) <= 12000 else out[:6000] + "\n...\n" + out[-6000:]


def sig_id(sig):
    return hashlib.sha1(sig.encode()).hexdigest()[:12]


STDS = ["2008"] * 6 + ["2019"] * 3 + ["93", "2002"]


def cmd_run(a):
    corpus = Corpus(a.corpus)
    lo, hi = (int(x) for x in a.seeds.split(".."))
    os.makedirs(a.out, exist_ok=True)
    work = tempfile.mkdtemp(prefix="crashfuzz-", dir=a.work)
    runner = Runner(a.nvc, a.timeout, a.rss_mb, run=a.run)
    t0 = time.time()
    stats = dict(inputs=0, execs={}, crashes=0, seconds=0, first=lo, next=lo, by_kind={}, by_sig={})
    deadline = t0 + a.max_minutes * 60 if a.max_minutes else None

    def one(seed):
        if deadline and time.time() > deadline:
            return seed, None, None
        name, text, muts, path = mutant(corpus, seed, a.lang)
        std = STDS[seed % len(STDS)]
        return seed, (name, text, muts, path, std), runner.check(name, text, os.path.join(work, "w%d" % seed), std)

    done = lo
    with ThreadPoolExecutor(a.jobs) as ex:
        for seed, inp, res in ex.map(one, range(lo, hi + 1)):
            if inp is None:
                break
            done = seed + 1
            stats["inputs"] += 1
            if res is None:
                continue
            kind, sig, stage, cmd, out = res
            name, text, muts, path, std = inp
            stats["crashes"] += 1
            stats["by_kind"][kind] = stats["by_kind"].get(kind, 0) + 1
            n = stats["by_sig"][sig] = stats["by_sig"].get(sig, 0) + 1
            d = os.path.join(a.out, "crashes", sig_id(sig))
            if n <= a.keep:
                os.makedirs(d, exist_ok=True)
                with open(os.path.join(d, "%d.%s" % (seed, name.split(".")[1])), "w", encoding="latin-1") as f:
                    f.write(text)
                with open(os.path.join(d, "%d.json" % seed), "w") as f:
                    json.dump(dict(seed=seed, sig=sig, kind=kind, stage=stage, cmd=cmd[1:], std=std, mutators=muts,
                                   base=os.path.basename(path), out=_clip(out)), f, indent=1)
    shutil.rmtree(work, ignore_errors=True)
    stats["seconds"] = round(time.time() - t0, 1)
    stats["next"] = done
    stats["execs"] = runner.execs
    with open(os.path.join(a.out, "stats.json"), "w") as f:
        json.dump(stats, f, indent=1, sort_keys=True)
    print("CRASHFUZZ seeds=%d..%d inputs=%d execs=%d crashes=%d signatures=%d seconds=%d next=%d %s" % (
        lo, hi, stats["inputs"], sum(runner.execs.values()), stats["crashes"], len(stats["by_sig"]), stats["seconds"], done,
        " ".join("%s=%d" % kv for kv in sorted(stats["by_kind"].items()))))


# ---------------------------------------------------------------- minimiser

def ddmin(items, test, budget):
    """delta debugging over a list; test(list) is true when the reduced list still fails.  budget = [remaining tests]"""
    n = 2
    while len(items) >= 2 and budget[0] > 0:
        size = max(1, len(items) // n)
        chunks = [items[i:i + size] for i in range(0, len(items), size)]
        reduced = False
        for i in range(len(chunks)):
            if budget[0] <= 0:
                break
            rest = [x for j, ch in enumerate(chunks) if j != i for x in ch]
            budget[0] -= 1
            if rest and test(rest):
                items, n, reduced = rest, max(n - 1, 2), True
                break
        if not reduced:
            if size == 1:
                break
            n = min(len(items), n * 2)
    return items


def minimise(runner, name, text, sig, work, std=None, budget=600):
    """smallest text found that still gives the signature: lines first, then tokens"""
    vhdl = name.endswith(VHDL_EXT)
    left = [budget]

    def same(t):
        r = runner.check(name, t, work, std)
        return r is not None and r[1] == sig

    if not same(text):
        return None
    lines = ddmin(text.splitlines(True), lambda ls: same("".join(ls)), left)
    text = "".join(lines)
    for _ in range(2):
        s = Src(text, vhdl)
        keep = ddmin(list(range(len(s.sig))), lambda ps: same(_keep(s, ps)), left)
        new = _keep(s, keep)
        if new == text:
            break
        text = new
    text = re.sub(r"[ \t]+\n", "\n", re.sub(r"\n\s*\n+", "\n", text)).strip() + "\n"
    return text if same(text) else None


def _keep(s, ps):
    """text of s with only the significant tokens at positions ps (comments dropped, line structure kept)"""
    keep = set(s.sig[p] for p in ps)
    out = []
    for i, t in enumerate(s.toks):
        if i in keep:
            out.append(t)
        elif s.kind[i] == "ws":
            out.append("\n" if "\n" in t else " ")
    return re.sub(r" +", " ", "".join(out))


def cmd_min(a):
    with open(a.file, encoding="latin-1") as f:
        text = f.read()
    name = "m.vhd" if a.file.endswith(VHDL_EXT) else "m.sv"
    runner = Runner(a.nvc, a.timeout, a.rss_mb, a.std, a.run)
    work = tempfile.mkdtemp(prefix="crashfuzz-min-", dir=a.work)
    r = runner.check(name, text, os.path.join(work, "w"), a.std)
    if r is None:
        sys.exit("crashfuzz: %s does not crash" % a.file)
    sig = a.sig or r[1]
    print("signature: " + sig, file=sys.stderr)
    out = minimise(runner, name, text, sig, os.path.join(work, "w"), a.std, a.budget)
    shutil.rmtree(work, ignore_errors=True)
    if out is None:
        sys.exit("crashfuzz: not reproducible with signature " + sig)
    if a.out:
        with open(a.out, "w", encoding="latin-1") as f:
            f.write(out)
    else:
        sys.stdout.write(out)


def cmd_triage(a):
    """one cluster per signature over one or more run directories: count, smallest input minimised, stack"""
    sigs = {}
    for d in a.runs:
        try:
            with open(os.path.join(d, "stats.json")) as f:
                st = json.load(f)
        except OSError:
            continue
        for sig, n in st["by_sig"].items():
            e = sigs.setdefault(sig, dict(count=0, files=[]))
            e["count"] += n
            cd = os.path.join(d, "crashes", sig_id(sig))
            if os.path.isdir(cd):
                e["files"] += [os.path.join(cd, f) for f in os.listdir(cd) if not f.endswith(".json")]
    os.makedirs(a.out, exist_ok=True)
    runner0 = Runner(a.nvc, a.timeout, a.rss_mb)
    deadline = time.time() + a.max_minutes * 60 if a.max_minutes else float("inf")
    work = tempfile.mkdtemp(prefix="crashfuzz-tri-", dir=a.work)

    def one(item):
        sig, e = item
        cd = os.path.join(a.out, sig_id(sig))
        done = os.path.join(cd, "cluster.json")
        prior = 0
        if os.path.exists(done):          # an earlier triage: add the new count; minimise only if that was not done yet
            with open(done) as f:
                c = json.load(f)
            if c["minimised"] or not e["files"]:
                c["count"] += e["count"]
                with open(done, "w") as f:
                    json.dump(c, f, indent=1)
                return c
            prior = c["count"]
        os.makedirs(cd, exist_ok=True)
        files = sorted(e["files"], key=os.path.getsize)
        c = dict(sig=sig, id=sig_id(sig), count=prior + e["count"], lang="", stage="", min="", min_bytes=0, minimised=False)
        runner = runner0 if time.time() < deadline else None     # out of time: keep the raw input, minimise next time
        for path in files[:3]:
            with open(os.path.splitext(path)[0] + ".json") as f:
                meta = json.load(f)
            with open(path, encoding="latin-1") as f:
                text = f.read()
            ext = path.rsplit(".", 1)[1]
            c.update(lang="vhdl" if ext == "vhd" else "sv", stage=meta["stage"], std=meta["std"], cmd=meta["cmd"])
            red = None
            if runner:
                red = minimise(runner, "m." + ext, text, sig, os.path.join(work, sig_id(sig)), meta["std"], a.budget)
            if red is not None or not runner or path == files[min(2, len(files) - 1)]:
                c.update(min="min." + ext, min_bytes=len(red if red is not None else text), minimised=red is not None)
                with open(os.path.join(cd, "min." + ext), "w", encoding="latin-1") as f:
                    f.write(red if red is not None else text)
                out = meta["out"]
                if red is not None:
                    r = runner.check("m." + ext, red, os.path.join(work, sig_id(sig)), meta["std"])
                    out = _clip(r[4]) if r else out
                with open(os.path.join(cd, "output.txt"), "w") as f:
                    f.write(out)
                break
        with open(done, "w") as f:
            json.dump(c, f, indent=1)
        return c

    with ThreadPoolExecutor(a.jobs) as ex:
        cl = list(ex.map(one, sorted(sigs.items())))
    shutil.rmtree(work, ignore_errors=True)
    cl.sort(key=lambda c: -c["count"])
    with open(os.path.join(a.out, "clusters.tsv"), "w") as f:
        f.write("count\tid\tlang\tstage\tbytes\tminimised\tsignature\n")
        for c in cl:
            f.write("%d\t%s\t%s\t%s\t%d\t%s\t%s\n" % (c["count"], c["id"], c["lang"], c["stage"], c["min_bytes"],
                                                    "yes" if c["minimised"] else "no", c["sig"]))
    print("CRASHFUZZ-TRIAGE clusters=%d crashes=%d not-reproduced=%d" % (
        len(cl), sum(c["count"] for c in cl), sum(1 for c in cl if not c["minimised"])))


# ---------------------------------------------------------------- corpus

def cmd_corpus(a):
    """copy small HDL files of the given source trees into <out>/sv and <out>/vhdl (content-hashed names, no duplicates)"""
    seen, n = set(), {"sv": 0, "vhdl": 0}
    for sub in n:
        os.makedirs(os.path.join(a.out, sub), exist_ok=True)
    for root in a.dirs:
        tag = re.sub(r"\W+", "_", os.path.basename(os.path.normpath(root)))[:12]
        for dp, dn, fn in os.walk(root):
            dn.sort()
            if any(re.search(x, dp, re.I) for x in a.exclude):
                dn[:] = []
                continue
            for f in sorted(fn):
                ext = os.path.splitext(f)[1].lower()
                if ext not in SV_EXT + VHDL_EXT:
                    continue
                p = os.path.join(dp, f)
                try:
                    if os.path.islink(p) or not 20 <= os.path.getsize(p) <= a.max_bytes:
                        continue
                    with open(p, "rb") as fh:
                        data = fh.read()
                except OSError:
                    continue
                h = hashlib.sha1(data).hexdigest()[:10]
                if h in seen or b"\0" in data:
                    continue
                seen.add(h)
                sub = "vhdl" if ext in VHDL_EXT else "sv"
                n[sub] += 1
                with open(os.path.join(a.out, sub, "%s_%s_%s%s" % (tag, h, re.sub(r"\W+", "_", os.path.splitext(f)[0])[:30],
                                                                   ".vhd" if sub == "vhdl" else ".sv")), "wb") as fh:
                    fh.write(data)
    print("corpus: %d sv, %d vhdl files in %s" % (n["sv"], n["vhdl"], a.out))


# ---------------------------------------------------------------- selftest

_FAKE = r'''#!/usr/bin/env python3
import sys, os, time
a = sys.argv[1:]
if "-a" in a:
    t = open(a[-1], encoding="latin-1").read()
    if "CRASH_A" in t and "CRASH_B" in t:
        sys.stderr.write("** Fatal: bad thing 42\n[0x0000001] src/parse.c:10 p_thing\n[0x0000002] src/parse.c:20 p_file\n[0x3] src/nvc.c:1 main\n")
        sys.exit(1)
    if "HANG" in t:
        time.sleep(60)
    if "ASAN" in t:
        sys.stderr.write("==1==ERROR: AddressSanitizer: heap-use-after-free on address 0x1\n    #0 0x55 in sem_x /b/src/sem.c:5\n    #1 0x56 in main /b/src/nvc.c:9\n\nfreed by thread T0 here:\n    #0 0x1 in free x.c\n    #1 0x1 in other y.c:1\n")
        os.abort()
    if "syntax" in t:
        sys.stderr.write("** Error: unexpected\n"); sys.exit(1)
    sys.exit(0)
if "-e" in a:
    if a[-1] == "boom":
        sys.stderr.write("nvc: src/lower.c:77: lower_it: Assertion `x != NULL' failed.\n"); os.abort()
    sys.exit(0)
'''


def cmd_selftest(a):
    fails = []

    def check(what, ok):
        print("%s %s" % ("ok  " if ok else "FAIL", what))
        if not ok:
            fails.append(what)

    d = tempfile.mkdtemp(prefix="crashfuzz-selftest-")
    try:
        sv = "module top(input clk, output reg [3:0] q);\n  // c\n  always @(posedge clk) begin q <= q + 4'd1; end\nendmodule\n"
        vh = ("entity e is port (clk : in bit; q : out integer range 0 to 15); end entity;\n-- c\n"
              "architecture a of e is\nbegin\n  process (clk) begin if clk = '1' then q <= 3; end if; end process;\nend architecture;\n")
        for name, t in (("sv", sv), ("vhdl", vh)):
            s = Src(t, name == "vhdl")
            check("tokens round-trip (%s)" % name, s.text() == t)
            check("regions found (%s)" % name, len(s.regions()) >= 3)
        src = os.path.join(d, "src", "x")
        os.makedirs(src)
        for i in range(6):
            with open(os.path.join(src, "f%d.sv" % i), "w") as f:
                f.write(sv.replace("top", "top%d" % i))
            with open(os.path.join(src, "f%d.vhd" % i), "w") as f:
                f.write(vh.replace("15", str(15 + i)))
        os.makedirs(os.path.join(d, "src", "janus"))
        with open(os.path.join(d, "src", "janus", "j.vhd"), "w") as f:
            f.write(vh + "-- j\n")
        cdir = os.path.join(d, "corpus")
        cmd_corpus(argparse.Namespace(out=cdir, dirs=[os.path.join(d, "src")], max_bytes=6000, exclude=["janus"]))
        c = Corpus(cdir)
        check("corpus: 6 sv + 6 vhdl, excluded directory left out", len(c.files[False]) == 6 and len(c.files[True]) == 6)
        m1 = [mutant(c, s)[:3] for s in range(300)]
        m2 = [mutant(Corpus(cdir), s)[:3] for s in range(300)]
        check("mutants are deterministic", m1 == m2)
        used = set(n for m in m1 for n in m[2])
        check("every mutator applies (%d of %d)" % (len(used), len(MUTATORS)), len(used) == len(MUTATORS))
        check("mutants differ from each other", len(set(m[1] for m in m1)) > 250)
        fake = os.path.join(d, "fakenvc")
        with open(fake, "w") as f:
            f.write(_FAKE)
        os.chmod(fake, 0o755)
        r = Runner(fake, timeout=2)
        w = os.path.join(d, "w")
        check("clean input", r.check("m.sv", sv, w) is None)
        check("clean diagnostic is not a crash", r.check("m.sv", "syntax", w) is None)
        x = r.check("m.sv", "a\nCRASH_A x\nb\nc CRASH_B d\ne\n", w)
        check("fatal with trace -> signature", x is not None and x[1] == "fatal bad thing N @ p_thing < p_file")
        y = minimise(r, "m.sv", "a\nCRASH_A x\nb\nc CRASH_B d\ne\n", x[1], w)
        check("minimised to the two tokens", y is not None and y.split() == ["CRASH_A", "CRASH_B"])
        x = r.check("m.sv", "ASAN", w)
        check("sanitizer report -> signature of the first stack", x is not None and x[1] == "asan heap-use-after-free @ sem_x")
        x = r.check("m.sv", "HANG", w)
        check("timeout -> hang", x is not None and x[0] == "hang")
        x = r.check("m.sv", "module boom; endmodule\n", w)
        check("assertion while elaborating", x is not None and x[2] == "e" and x[1].startswith("assert lower.c lower_it: x != NULL"))
        check("crash words in echoed source text are not a crash",
              classify(1, "** Error: x\n 64 |  a;  // internal error happens here, Please report this bug\n", False) is None)
        check("abort without output -> signal", classify(-6, "", False) == ("signal", "signal 6 @ ?"))
        check("rss limit -> mem", classify(1, "==1==ERROR: AddressSanitizer: hard rss limit exhausted (2048Mb vs 2100Mb)", False)[0] == "mem")
        out = os.path.join(d, "run")
        cmd_run(argparse.Namespace(corpus=cdir, seeds="0..59", out=out, work=d, nvc=fake, timeout=2, rss_mb=64, run=False,
                                   jobs=4, max_minutes=0, lang=None, keep=5))
        with open(os.path.join(out, "stats.json")) as f:
            st = json.load(f)
        check("run: 60 inputs, stats written", st["inputs"] == 60 and st["next"] == 60)
        os.makedirs(os.path.join(out, "crashes", sig_id("fatal bad thing N @ p_thing < p_file")))
        st["by_sig"] = {"fatal bad thing N @ p_thing < p_file": 3}
        with open(os.path.join(out, "stats.json"), "w") as f:
            json.dump(st, f)
        base = os.path.join(out, "crashes", sig_id("fatal bad thing N @ p_thing < p_file"), "7")
        with open(base + ".sv", "w") as f:
            f.write("x CRASH_A\ny\nz CRASH_B\n")
        with open(base + ".json", "w") as f:
            json.dump(dict(stage="a", std="2008", cmd=[], out=""), f)
        tri = argparse.Namespace(nvc=fake, timeout=2, rss_mb=64, run=False, jobs=2, work=d, out=os.path.join(d, "cl"), budget=100,
                                 max_minutes=0, runs=[out])
        cmd_triage(tri)
        cmd_triage(tri)
        with open(os.path.join(d, "cl", sig_id("fatal bad thing N @ p_thing < p_file"), "cluster.json")) as f:
            cj = json.load(f)
        check("triage: minimised cluster, counts add up over two triage runs", cj["minimised"] and cj["count"] == 6 and cj["min_bytes"] < 20)
    finally:
        shutil.rmtree(d, ignore_errors=True)
    print("crashfuzz selftest: %s" % ("FAIL %d" % len(fails) if fails else "PASS"))
    sys.exit(1 if fails else 0)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    def common(p):
        p.add_argument("--nvc", required=True, help="nvc binary (a debug + ASan build finds the most)")
        p.add_argument("--timeout", type=int, default=30, help="seconds per nvc command (default 30)")
        p.add_argument("--rss-mb", type=int, default=2048, help="memory limit per nvc command (ASan hard_rss_limit_mb)")
        p.add_argument("--work", default=None, help="scratch directory (default: the system temporary directory)")
        p.add_argument("--run", action="store_true", help="also run the elaborated design for 100 ns")
        p.add_argument("--jobs", type=int, default=os.cpu_count() or 1)

    p = sub.add_parser("corpus", help="build a corpus directory from source trees")
    p.add_argument("--out", required=True)
    p.add_argument("--max-bytes", type=int, default=6000)
    p.add_argument("--exclude", action="append", default=[], help="skip directories whose path matches this regex")
    p.add_argument("dirs", nargs="+")
    p.set_defaults(fn=cmd_corpus)
    p = sub.add_parser("run", help="run mutants of a seed range")
    common(p)
    p.add_argument("--corpus", required=True)
    p.add_argument("--seeds", required=True, help="LO..HI (inclusive)")
    p.add_argument("--out", required=True)
    p.add_argument("--lang", choices=["sv", "vhdl"])
    p.add_argument("--keep", type=int, default=8, help="inputs kept per signature (default 8)")
    p.add_argument("--max-minutes", type=float, default=0, help="stop starting new inputs after this time (stats.json: next)")
    p.set_defaults(fn=cmd_run)
    p = sub.add_parser("triage", help="cluster by signature and minimise one input per cluster")
    common(p)
    p.add_argument("--out", required=True)
    p.add_argument("--budget", type=int, default=600, help="nvc runs per minimisation")
    p.add_argument("--max-minutes", type=float, default=0, help="stop minimising after this time (the rest keeps its raw input)")
    p.add_argument("runs", nargs="+", help="output directories of run")
    p.set_defaults(fn=cmd_triage)
    p = sub.add_parser("min", help="minimise one crashing file")
    common(p)
    p.add_argument("--std", default=None)
    p.add_argument("--sig", default=None, help="signature to keep (default: that of the file)")
    p.add_argument("--budget", type=int, default=1500)
    p.add_argument("--out", default=None)
    p.add_argument("file")
    p.set_defaults(fn=cmd_min)
    p = sub.add_parser("mutant", help="print the mutant of one seed")
    p.add_argument("--corpus", required=True)
    p.add_argument("--lang", choices=["sv", "vhdl"])
    p.add_argument("seed", type=int)
    p.set_defaults(fn=lambda a: sys.stdout.write(mutant(Corpus(a.corpus), a.seed, a.lang)[1]))
    p = sub.add_parser("selftest", help="check the tool itself (no nvc needed)")
    p.set_defaults(fn=cmd_selftest)
    a = ap.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
