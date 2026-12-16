library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity ieeewarn1 is
end entity;

architecture test of ieeewarn1 is
begin
    p1: process is
        variable v : unsigned(3 downto 0) := "01X1";
        variable i : integer;
    begin
        for n in 1 to 100 loop
            i := to_integer(v);     -- Same call site 100 times
            wait for 1 ns;
        end loop;
        i := to_integer(v);         -- A different call site
        wait;
    end process;
end architecture;
