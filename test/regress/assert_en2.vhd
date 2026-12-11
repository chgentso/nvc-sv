entity assert_en2 is
end entity;

use std.env.all;
library ieee;
use ieee.math_real.all;
use ieee.numeric_std.all;

architecture test of assert_en2 is
begin

    p1: process is
        variable x : real;
        variable u : unsigned(3 downto 0);
    begin
        -- The messages of IEEE package subprograms are assertions
        SetVhdlAssertEnable(ERROR, false);
        x := sqrt(-1.0);
        assert x = 0.0;
        u := to_unsigned(1, 4) / to_unsigned(0, 4);   -- Division by zero
        assert not GetVhdlAssertEnable(ERROR);
        SetVhdlAssertEnable(ERROR, true);
        assert GetVhdlAssertEnable(ERROR);
        wait;
    end process;

end architecture;
