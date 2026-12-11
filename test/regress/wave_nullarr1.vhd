-- Null arrays of elements other than characters next to a signal which
-- changes: they have no elements to write to the waveform
library ieee;
use ieee.std_logic_1164.all;

entity wave_nullarr1 is
end entity;

architecture test of wave_nullarr1 is
    type slv_array is array (natural range <>) of std_logic_vector(3 downto 0);
    type null_slv_array is array (natural range <>) of std_logic_vector(0 to -1);
    type slv_array2 is array (natural range <>) of slv_array(1 to 0);

    signal iv   : integer_vector(3 downto 4);
    signal bv   : boolean_vector(1 to 0);
    signal rv   : real_vector(1 to 0);
    signal tv   : time_vector(1 to 0);
    signal av   : slv_array(7 downto 8);
    signal nv   : null_slv_array(1 to 2);
    signal a2   : slv_array2(0 to 1);
    signal sv   : std_logic_vector(3 downto 4);
    signal cnt  : integer := 0;
begin

    process is
    begin
        for i in 1 to 3 loop
            wait for 1 ns;
            cnt <= i;
        end loop;
        wait;
    end process;

end architecture;
