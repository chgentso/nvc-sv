-- T'BASE'LEFT must give the bound of the base type, not of the subtype

entity attr_base1 is
end entity;

architecture test of attr_base1 is
    subtype small is integer range 1 to 3;
    type en is (r, s, t, u);
    subtype sen is en range s to t;
    subtype sreal is real range 0.0 to 1.0;
begin
    process is
    begin
        assert small'base'left = integer'left;
        assert small'base'right = integer'right;
        assert small'base'low = integer'low;
        assert small'base'high = integer'high;
        assert small'base'ascending;
        assert sen'base'left = r;
        assert sen'base'right = u;
        assert sen'base'low = r;
        assert sen'base'high = u;
        assert sreal'base'low = real'low;
        assert sreal'base'high = real'high;
        assert small'left = 1;
        assert sen'right = t;
        wait;
    end process;
end architecture;
