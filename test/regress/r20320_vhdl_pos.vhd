-- Regression test for VHDL-2019 value/image, math_real overflow, textio
-- based-real exponents, and std.reflection length (R25-2, 3, 4, 5, 6, 7,
-- 15, 16).

library ieee;
use ieee.math_real.all;
use std.textio.all;
use std.reflection.all;

entity r20320_vhdl_pos is
end entity;

architecture test of r20320_vhdl_pos is
    type rec_pair is record
        a : integer;
        b : integer;
    end record;

    type rec_uarr is record
        a : integer_vector;
        b : integer;
    end record;

    type empty_rec is record
    end record;

    type mat2 is array (1 to 2, 1 to 3) of integer;
    type mat2_u is array (natural range <>, natural range <>) of integer;
    type mat3 is array (1 to 2, 1 to 2, 1 to 2) of integer;
    type bit_mat2 is array (1 to 2, 1 to 2) of bit;
    type int_arr is array (natural range <>) of integer;

    subtype empty_int is integer range 1 to 0;
    subtype small_int is integer range 5 to 10;
    subtype full_pos is integer range 1 to integer'high;
    subtype neg_almost_half is integer range integer'low to -2;

    constant c_pair : rec_pair := rec_pair'value("(10, 20)");
    constant c_exp  : real := exp(1000.0);
begin
    process is
        variable vp   : rec_pair;
        variable vu   : rec_uarr(a(1 to 2));
        variable er   : empty_rec;
        variable a2   : mat2 := ((1, 2, 3), (4, 5, 6));
        variable a3   : mat3 := (((1, 2), (3, 4)), ((5, 6), (7, 8)));
        variable bm2  : bit_mat2 := (('0', '1'), ('1', '0'));
        variable n1   : int_arr(1 to 0);
        variable n2a  : mat2_u(1 to 0, 1 to 3);
        variable n2b  : mat2_u(1 to 2, 1 to 0);
        variable r    : real;
        variable iv   : integer;
        variable l    : line;
        variable good : boolean;
    begin
        -- R25-2: record 'value in variable assignment and constant
        vp := rec_pair'value("(1,2)");
        assert vp.a = 1 and vp.b = 2 severity failure;
        assert c_pair.a = 10 and c_pair.b = 20 severity failure;

        -- R25-3: record with unconstrained array field 'value
        vu := rec_uarr'value("((1,2),3)");
        assert vu.a(1) = 1 and vu.a(2) = 2 and vu.b = 3 severity failure;
        assert to_string(rec_uarr'value("((7,8,9),4)")) = "((7,8,9),4)"
            severity failure;

        -- R25-4: empty / all-whitespace character array 'value
        assert bit_vector'value("")'length = 0 severity failure;
        assert bit_vector'value("   ")'length = 0 severity failure;
        assert string'value("")'length = 0 severity failure;
        assert string'value("   ")'length = 0 severity failure;
        assert bit_vector'value(" 1010 ") = "1010" severity failure;

        -- R25-5: boundary integer 'value including integer'low and 0e<huge>
        iv := integer'value("-9223372036854775808");
        assert iv = integer'low severity failure;
        iv := integer'value("9223372036854775807");
        assert iv = integer'high severity failure;
        iv := integer'value("0e99999999999999999999");
        assert iv = 0 severity failure;

        -- R25-6: IEEE.MATH_REAL intrinsics clamp overflow cleanly
        assert c_exp = real'high severity failure;
        r := exp(1000.0);
        assert r = real'high severity failure;
        r := exp(-1000.0);
        assert r = 0.0 severity failure;
        r := sinh(1000.0);
        assert r = real'high severity failure;
        r := sinh(-1000.0);
        assert r = real'low severity failure;
        r := cosh(1000.0);
        assert r > 0.0 and r <= real'high severity failure;
        r := 10.0 ** 400.0;
        assert r = real'high severity failure;
        r := 10 ** 400.0;
        assert r = real'high severity failure;
        r := 10.0 ** (-400.0);
        assert r = 0.0 severity failure;

        -- R25-7: textio read(real/integer) based literal integer'low guards
        l := new string'("16#1#e9223372036854775808");
        read(l, r, good);
        assert not good severity failure;
        deallocate(l);

        l := new string'("16#1#e-9223372036854775808");
        read(l, r, good);
        assert not good severity failure;
        deallocate(l);

        l := new string'("9223372036854775808#1.0#");
        read(l, r, good);
        assert not good severity failure;
        deallocate(l);

        l := new string'("9223372036854775808#1#");
        read(l, iv, good);
        assert not good severity failure;
        deallocate(l);

        l := new string'("16#0#e9223372036854775807");
        read(l, r, good);
        assert good and r = 0.0 severity failure;
        deallocate(l);

        -- R25-15: composite to_string / 'image for empty and multi-dim types
        assert to_string(er) = "()" severity failure;
        assert empty_rec'image(er) = "()" severity failure;
        assert to_string(a2) = "((1,2,3),(4,5,6))" severity failure;
        assert mat2'image(a2) = "((1,2,3),(4,5,6))" severity failure;
        assert to_string(a3) = "(((1,2),(3,4)),((5,6),(7,8)))" severity failure;
        assert to_string(bm2) = "((0,1),(1,0))" severity failure;
        assert bit_mat2'image(bm2) = "(('0','1'),('1','0'))" severity failure;
        assert to_string(n1) = "()" severity failure;
        assert int_arr'image(n1) = "()" severity failure;
        assert to_string(n2a) = "()" severity failure;
        assert to_string(n2b) = "((),())" severity failure;

        -- R25-16: std.reflection length without signed 64-bit overflow
        assert integer'reflect.to_integer.length = index'high severity failure;
        assert natural'reflect.to_integer.length = index'high severity failure;
        assert time'reflect.to_physical.length = index'high severity failure;
        assert full_pos'reflect.to_integer.length = index'high severity failure;
        assert neg_almost_half'reflect.to_integer.length = index'high
            severity failure;
        assert small_int'reflect.to_integer.length = 6 severity failure;
        assert empty_int'reflect.to_integer.length = 0 severity failure;

        wait;
    end process;
end architecture;
