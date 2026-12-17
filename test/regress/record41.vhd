library ieee;
use ieee.numeric_bit.all;

entity record41 is
end entity;

architecture test of record41 is
    type pair_t is record
        a : unsigned(3 downto 0);
        b : unsigned(3 to 0);           -- Null range
    end record;

    -- The calls are folded during analysis
    constant c1 : pair_t := (to_unsigned(5, 4), to_unsigned(0, 0));   -- OK
begin

    check: process is
        constant c2 : pair_t := (to_unsigned(5, 4), to_unsigned(0, 2));  -- Error
    begin
        assert c1.a = "0101";
        assert c1.b'length = 0;
        report "should not get here";
        wait;
    end process;

end architecture;
