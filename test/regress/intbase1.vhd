-- Predefined integer operations evaluate in the anonymous signed base type
-- (at least 32-bit signed in VHDL-93/2008, 64-bit in VHDL-2019), even when
-- the declared integer type uses a narrower or unsigned storage representation
entity intbase1 is
end entity;

architecture test of intbase1 is
    type narrow_s is range -500 to 500;
    type narrow_u is range 0 to 10;
    type wide_u is range 0 to 3000000000;
    type narrow_s_ptr is access narrow_s;
begin
    process is
        variable a, b : narrow_s := 365;
        variable c    : narrow_s;
        variable p1   : narrow_s_ptr := new narrow_s'(365);
        variable p2   : narrow_s_ptr := new narrow_s'(365);
        variable u1   : narrow_u := 3;
        variable u2   : narrow_u := 8;
        variable u3   : narrow_u;
        variable w1   : wide_u := 2500000000;
        variable w2   : wide_u := 2600000000;
    begin
        -- Exceeds signed 16-bit range (32767)
        assert (a * b) = 133225;
        assert (p1.all * p2.all) = 133225;
        assert (a + b) = 730;
        assert (a * b + a + b) = 133955;
        assert (a * b) > 100000;
        assert (a * b) < 200000;
        assert minimum(a * b, 200000) = 133225;
        assert maximum(a * b, 100000) = 133225;

        -- Intermediate exceeds int16_t, final result back in subtype
        c := (a * b) / 365;
        assert c = 365;
        c := minimum(a * b, 100);
        assert c = 100;

        -- Conversions from widened intermediate values
        assert integer(a * b) = 133225;
        assert abs(real(a * b) - 133225.0) < 0.5;
        assert narrow_s'pos(a * b) = 133225;

        -- Unsigned narrow type with negative and >255 intermediates
        assert (u1 - u2) = -5;
        assert (-u2) = -8;
        assert abs(u1 - u2) = 5;
        u3 := abs(u1 - u2);
        assert u3 = 5;
        assert (u1 * u2 * 100) = 2400;
        u3 := (u1 * u2 * 100) / 400;
        assert u3 = 6;
        assert integer(u1 - u2) = -5;

        -- Unsigned 32-bit type with negative and >UINT32_MAX intermediates
        assert (w1 - w2) = -100000000;
        assert (w1 + w2) = 5100000000;

        deallocate(p1);
        deallocate(p2);
        wait;
    end process;
end architecture;
