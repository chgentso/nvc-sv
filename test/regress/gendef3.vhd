library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sub is
    generic ( N : natural := 9 );
    port ( s : in std_logic_vector(11 downto 0) );
end entity;

architecture test of sub is
    subtype row_t is unsigned(N - 1 downto 0);

    function f (row : row_t) return unsigned is
    begin
        return row(2 downto 0);
    end function;

    signal pipe : std_logic_vector(1 to N - 8);
    signal nul  : std_logic_vector(1 to N - 8);
begin

    p1: process is
        variable r : unsigned(2 downto 0);
    begin
        wait for 1 ns;
        -- Parameter must be converted to the bounds of ROW_T
        r := f(unsigned(s(11 downto 3)));
        assert r = "101" report to_string(r);
        assert pipe'length = 1;
        wait;
    end process;

    -- A null slice assignment when N takes its default must fold away
    p2: process (nul) is
    begin
        pipe(2 to N - 8) <= nul(1 to N - 9);
    end process;

end architecture;

-------------------------------------------------------------------------------

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity gendef3 is
end entity;

architecture test of gendef3 is
    signal s : std_logic_vector(11 downto 0) := "000000101000";
begin
    u: entity work.sub port map ( s );
end architecture;
