-- Predefined relational and min/max operators work on values of the
-- base type, so their operands need not lie within the formal subtype
entity predefrel1 is
end entity;

architecture test of predefrel1 is
    type my_int is range -500 to 500;
    type my_real is range -2000.0 to 2000.0;
begin
    process is
        variable a, b : my_int := 365;
        variable c : my_int := 50;
        variable x, y : my_real := 365.12;
    begin
        assert (a + b) = 730;
        assert (a + b) /= 729;
        assert (c * c) > 2000;
        assert (c * c) >= 2500;
        assert (a + b) < 1000;
        assert (a + b) <= 730;
        assert minimum(a + b, 800) = 730;
        assert maximum(a + b, 600) = 730;

        assert (x * y) > 133300.0;
        assert (x * y - 133312.6144) < 0.0001;
        assert (x + y) /= 0.0;
        assert (x + y) <= 730.25;
        assert (x + y) >= 730.23;
        assert minimum(x * y, 200000.0) > 133300.0;
        assert maximum(x * y, 100000.0) > 133300.0;
        wait;
    end process;
end architecture;
