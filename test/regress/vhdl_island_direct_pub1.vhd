library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity direct_pub_dut is
    port (
        clk      : in    std_logic;
        din      : in    std_logic_vector(31 downto 0);
        narrow_o : out   std_logic_vector(3 downto 0);
        wide_o   : out   std_logic_vector(31 downto 0);
        comb_o   : out   std_logic_vector(7 downto 0);
        io_p     : inout std_logic_vector(3 downto 0)
    );
end entity;

architecture rtl of direct_pub_dut is
    signal r_narrow : std_logic_vector(3 downto 0) := x"0";
    signal r_wide   : std_logic_vector(31 downto 0) := x"00000000";
begin
    p_ff : process (clk) is
    begin
        if rising_edge(clk) then
            r_narrow <= din(3 downto 0);
            r_wide   <= din xor x"A5A55A5A";
        end if;
    end process;

    p_comb : process (r_narrow, r_wide) is
    begin
        narrow_o <= r_narrow;
        wide_o   <= r_wide;
        comb_o   <= r_wide(7 downto 0) xor (r_narrow & r_narrow);
        io_p     <= r_narrow xor x"5";
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_island_direct_pub1 is
end entity;

architecture tb of vhdl_island_direct_pub1 is
    signal clk      : std_logic := '0';
    signal din      : std_logic_vector(31 downto 0) := x"00000000";
    signal narrow_o : std_logic_vector(3 downto 0);
    signal wide_o   : std_logic_vector(31 downto 0);
    signal comb_o   : std_logic_vector(7 downto 0);
    signal io_p     : std_logic_vector(3 downto 0);
    signal ext_drv  : std_logic_vector(3 downto 0) := "ZZZZ";
begin
    dut : entity work.direct_pub_dut
        port map (
            clk      => clk,
            din      => din,
            narrow_o => narrow_o,
            wide_o   => wide_o,
            comb_o   => comb_o,
            io_p     => io_p
        );

    -- External second driver on io_p
    io_p <= ext_drv;

    p_mon : process (narrow_o, wide_o, comb_o, io_p) is
        variable dcnt  : integer := 0;
        variable lastt : time := -1 ns;
    begin
        if now /= lastt then
            lastt := now;
            dcnt  := 0;
        else
            dcnt := dcnt + 1;
        end if;
        report "MON t=" & time'image(now) & " d=" & integer'image(dcnt)
            & " n=" & to_hstring(narrow_o)
            & " w=" & to_hstring(wide_o)
            & " c=" & to_hstring(comb_o)
            & " io=" & to_string(io_p)
            & " ev=" & boolean'image(narrow_o'event)
            & " act=" & boolean'image(wide_o'active);
    end process;

    p_stim : process is
    begin
        for i in 1 to 6 loop
            wait for 5 ns;
            din <= std_logic_vector(to_unsigned(i * 16#1111111#, 32));
            if i = 3 then
                narrow_o <= force x"F";
            elsif i = 5 then
                narrow_o <= release;
            end if;
            if i = 4 then
                ext_drv <= "0000";
            else
                ext_drv <= "ZZZZ";
            end if;
            clk <= '1';
            wait for 5 ns;
            clk <= '0';
        end loop;
        wait for 10 ns;
        report "PASS vhdl_island_direct_pub1";
        wait;
    end process;
end architecture;
