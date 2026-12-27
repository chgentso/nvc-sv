set -xe

# Functions with identical IR shape that differ only in a fused direct-ABI
# intrinsic callee (e.g. numeric_std "+" vs "-", "=" vs "/=", "<" vs ">",
# signed vs unsigned resize/to_integer) must not share a JIT cache entry.
# Using a non-static record-derived variable forces the non-MIR IR cache key
# path (where J_CALL callees are canonicalized to relocation slot indices).

CDIR="$(pwd)/jcache_direct"
rm -rf "$CDIR"

cat >direct1.vhd <<'EOF2'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package direct1_pkg is
    type fmt_t is record
        s : integer;
        i : integer;
        f : integer;
    end record;
    constant null_fmt_c : fmt_t := (0, 0, 0);
    function fmt_w(fm : fmt_t) return natural;
    function choose_fmt(c : boolean; a, b : fmt_t) return fmt_t;
    function fn_add_s(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return std_logic_vector;
    function fn_sub_s(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return std_logic_vector;
    function fn_add_u(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return std_logic_vector;
    function fn_sub_u(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return std_logic_vector;
    function fn_eq_slv(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return boolean;
    function fn_neq_slv(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return boolean;
    function fn_lt_s(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return boolean;
    function fn_gt_s(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return boolean;
    function fn_resize_u(a : std_logic_vector; af : fmt_t; rf : fmt_t := null_fmt_c) return std_logic_vector;
    function fn_resize_s(a : std_logic_vector; af : fmt_t; rf : fmt_t := null_fmt_c) return std_logic_vector;
    function fn_to_int_u(a : std_logic_vector; af : fmt_t; rf : fmt_t := null_fmt_c) return integer;
    function fn_to_int_s(a : std_logic_vector; af : fmt_t; rf : fmt_t := null_fmt_c) return integer;
end package;

package body direct1_pkg is
    function fmt_w(fm : fmt_t) return natural is
    begin
        return fm.s + fm.i + fm.f;
    end function;

    function choose_fmt(c : boolean; a, b : fmt_t) return fmt_t is
    begin
        if c then return a; else return b; end if;
    end function;

    function fn_add_s(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return std_logic_vector is
        constant mf : fmt_t := (1, af.i, af.f);
        constant outf : fmt_t := choose_fmt(rf = null_fmt_c, mf, rf);
        variable av : std_logic_vector(fmt_w(mf) - 1 downto 0);
        variable bv : std_logic_vector(fmt_w(mf) - 1 downto 0);
        variable mv : std_logic_vector(fmt_w(mf) - 1 downto 0);
    begin
        av := a;
        bv := b;
        mv := std_logic_vector(signed(av) + signed(bv));
        return mv;
    end function;

    function fn_sub_s(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return std_logic_vector is
        constant mf : fmt_t := (1, af.i, af.f);
        constant outf : fmt_t := choose_fmt(rf = null_fmt_c, mf, rf);
        variable av : std_logic_vector(fmt_w(mf) - 1 downto 0);
        variable bv : std_logic_vector(fmt_w(mf) - 1 downto 0);
        variable mv : std_logic_vector(fmt_w(mf) - 1 downto 0);
    begin
        av := a;
        bv := b;
        mv := std_logic_vector(signed(av) - signed(bv));
        return mv;
    end function;

    function fn_add_u(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return std_logic_vector is
        constant mf : fmt_t := (1, af.i, af.f);
        constant outf : fmt_t := choose_fmt(rf = null_fmt_c, mf, rf);
        variable av : std_logic_vector(fmt_w(mf) - 1 downto 0);
        variable bv : std_logic_vector(fmt_w(mf) - 1 downto 0);
        variable mv : std_logic_vector(fmt_w(mf) - 1 downto 0);
    begin
        av := a;
        bv := b;
        mv := std_logic_vector(unsigned(av) + unsigned(bv));
        return mv;
    end function;

    function fn_sub_u(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return std_logic_vector is
        constant mf : fmt_t := (1, af.i, af.f);
        constant outf : fmt_t := choose_fmt(rf = null_fmt_c, mf, rf);
        variable av : std_logic_vector(fmt_w(mf) - 1 downto 0);
        variable bv : std_logic_vector(fmt_w(mf) - 1 downto 0);
        variable mv : std_logic_vector(fmt_w(mf) - 1 downto 0);
    begin
        av := a;
        bv := b;
        mv := std_logic_vector(unsigned(av) - unsigned(bv));
        return mv;
    end function;

    function fn_eq_slv(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return boolean is
        constant mf : fmt_t := (1, af.i, af.f);
        constant outf : fmt_t := choose_fmt(rf = null_fmt_c, mf, rf);
        variable av : std_logic_vector(fmt_w(mf) - 1 downto 0);
        variable bv : std_logic_vector(fmt_w(mf) - 1 downto 0);
    begin
        av := a;
        bv := b;
        return av = bv;
    end function;

    function fn_neq_slv(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return boolean is
        constant mf : fmt_t := (1, af.i, af.f);
        constant outf : fmt_t := choose_fmt(rf = null_fmt_c, mf, rf);
        variable av : std_logic_vector(fmt_w(mf) - 1 downto 0);
        variable bv : std_logic_vector(fmt_w(mf) - 1 downto 0);
    begin
        av := a;
        bv := b;
        return av /= bv;
    end function;

    function fn_lt_s(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return boolean is
        constant mf : fmt_t := (1, af.i, af.f);
        constant outf : fmt_t := choose_fmt(rf = null_fmt_c, mf, rf);
        variable av : std_logic_vector(fmt_w(mf) - 1 downto 0);
        variable bv : std_logic_vector(fmt_w(mf) - 1 downto 0);
    begin
        av := a;
        bv := b;
        return signed(av) < signed(bv);
    end function;

    function fn_gt_s(a, b : std_logic_vector; af, bf : fmt_t; rf : fmt_t := null_fmt_c) return boolean is
        constant mf : fmt_t := (1, af.i, af.f);
        constant outf : fmt_t := choose_fmt(rf = null_fmt_c, mf, rf);
        variable av : std_logic_vector(fmt_w(mf) - 1 downto 0);
        variable bv : std_logic_vector(fmt_w(mf) - 1 downto 0);
    begin
        av := a;
        bv := b;
        return signed(av) > signed(bv);
    end function;

    function fn_resize_u(a : std_logic_vector; af : fmt_t; rf : fmt_t := null_fmt_c) return std_logic_vector is
        constant mf : fmt_t := (1, af.i, af.f);
        constant outf : fmt_t := choose_fmt(rf = null_fmt_c, mf, rf);
        variable av : std_logic_vector(fmt_w(mf) - 1 downto 0);
    begin
        av := a;
        return std_logic_vector(resize(unsigned(av), 12));
    end function;

    function fn_resize_s(a : std_logic_vector; af : fmt_t; rf : fmt_t := null_fmt_c) return std_logic_vector is
        constant mf : fmt_t := (1, af.i, af.f);
        constant outf : fmt_t := choose_fmt(rf = null_fmt_c, mf, rf);
        variable av : std_logic_vector(fmt_w(mf) - 1 downto 0);
    begin
        av := a;
        return std_logic_vector(resize(signed(av), 12));
    end function;

    function fn_to_int_u(a : std_logic_vector; af : fmt_t; rf : fmt_t := null_fmt_c) return integer is
        constant mf : fmt_t := (1, af.i, af.f);
        constant outf : fmt_t := choose_fmt(rf = null_fmt_c, mf, rf);
        variable av : std_logic_vector(fmt_w(mf) - 1 downto 0);
    begin
        av := a;
        return to_integer(unsigned(av));
    end function;

    function fn_to_int_s(a : std_logic_vector; af : fmt_t; rf : fmt_t := null_fmt_c) return integer is
        constant mf : fmt_t := (1, af.i, af.f);
        constant outf : fmt_t := choose_fmt(rf = null_fmt_c, mf, rf);
        variable av : std_logic_vector(fmt_w(mf) - 1 downto 0);
    begin
        av := a;
        return to_integer(signed(av));
    end function;
end package body;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.direct1_pkg.all;

entity direct1 is
end entity;

architecture sim of direct1 is
begin
    process
        variable a : std_logic_vector(7 downto 0) := x"fa"; -- -6 signed, 250 unsigned
        variable b : std_logic_vector(7 downto 0) := x"03"; --  3
        constant fm : fmt_t := (1, 4, 3);
    begin
        for i in 1 to 200 loop
            assert fn_add_s(a, b, fm, fm, fm) = x"fd" report "add_s mismatch" severity failure;
            assert fn_sub_s(a, b, fm, fm, fm) = x"f7" report "sub_s mismatch" severity failure;
            assert fn_add_u(a, b, fm, fm, fm) = x"fd" report "add_u mismatch" severity failure;
            assert fn_sub_u(a, b, fm, fm, fm) = x"f7" report "sub_u mismatch" severity failure;
            assert not fn_eq_slv(a, b, fm, fm, fm) report "eq_slv mismatch" severity failure;
            assert fn_neq_slv(a, b, fm, fm, fm) report "neq_slv mismatch" severity failure;
            assert fn_lt_s(a, b, fm, fm, fm) report "lt_s mismatch" severity failure;
            assert not fn_gt_s(a, b, fm, fm, fm) report "gt_s mismatch" severity failure;
            assert fn_resize_u(a, fm, fm) = x"0fa" report "resize_u mismatch" severity failure;
            assert fn_resize_s(a, fm, fm) = x"ffa" report "resize_s mismatch" severity failure;
            assert fn_to_int_u(a, fm, fm) = 250 report "to_int_u mismatch" severity failure;
            assert fn_to_int_s(a, fm, fm) = -6 report "to_int_s mismatch" severity failure;
        end loop;
        wait;
    end process;
end architecture;
EOF2

nvc-sv --std=2008 -a direct1.vhd -e direct1

export NVC_JIT_THRESHOLD=10
export NVC_JIT_ASYNC=0
export NVC_JIT_LOG=1
export NVC_JIT_CACHE_DIR="$CDIR"

# Cold run: every pair compiles independently with a distinct cache key
nvc-sv -r direct1 > cold.out 2> cold.log
grep -q "FN_ADD_S.*\[cache miss\]" cold.log
grep -q "FN_SUB_S.*\[cache miss\]" cold.log
grep -q "FN_RESIZE_U.*\[cache miss\]" cold.log
grep -q "FN_RESIZE_S.*\[cache miss\]" cold.log

# Warm run: every pair loads its own cached object without collision
nvc-sv -r direct1 > warm.out 2> warm.log
grep -q "FN_ADD_S.*\[cache hit\]" warm.log
grep -q "FN_SUB_S.*\[cache hit\]" warm.log
grep -q "FN_RESIZE_U.*\[cache hit\]" warm.log
grep -q "FN_RESIZE_S.*\[cache hit\]" warm.log

rm -rf "$CDIR"
