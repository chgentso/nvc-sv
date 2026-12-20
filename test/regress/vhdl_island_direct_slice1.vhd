library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity ds_src is
    port (
        clk    : in  std_logic;
        din    : in  std_logic_vector(11 downto 0);
        bus12  : out std_logic_vector(11 downto 0);
        wide96 : out std_logic_vector(95 downto 0);
        gap0   : out std_logic
    );
end entity;

architecture rtl of ds_src is
    signal r_b : std_logic_vector(11 downto 0) := (others => '0');
    signal r_w : std_logic_vector(95 downto 0) := (others => '0');
begin
    p_ff : process (clk) is
    begin
        if rising_edge(clk) then
            r_b <= din;
            r_w <= din & not din & din & not din
                 & din & not din & din & not din;
        end if;
    end process;

    p_comb : process (r_b, r_w) is
    begin
        bus12  <= r_b;
        wide96 <= r_w;
        gap0   <= r_b(0) xor r_b(1);
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity ds_slice_hi is
    port (
        clk   : in  std_logic;
        hi7   : in  std_logic_vector(6 downto 0);
        whi48 : in  std_logic_vector(47 downto 0);
        y_hi  : out std_logic_vector(6 downto 0);
        w_hi  : out std_logic_vector(7 downto 0)
    );
end entity;

architecture rtl of ds_slice_hi is
    signal r_y : std_logic_vector(6 downto 0) := (others => '0');
    signal r_w : std_logic_vector(7 downto 0) := (others => '0');
begin
    p_ff : process (clk) is
    begin
        if rising_edge(clk) then
            r_y <= hi7 xor "1010101";
            r_w <= whi48(47 downto 40) xor whi48(7 downto 0);
        end if;
    end process;

    p_comb : process (r_y, r_w) is
    begin
        y_hi <= r_y;
        w_hi <= r_w;
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity ds_slice_lo is
    port (
        clk   : in  std_logic;
        lo5   : in  std_logic_vector(4 downto 0);
        wlo48 : in  std_logic_vector(47 downto 0);
        y_lo  : out std_logic_vector(4 downto 0);
        w_lo  : out std_logic_vector(7 downto 0)
    );
end entity;

architecture rtl of ds_slice_lo is
    signal r_y : std_logic_vector(4 downto 0) := (others => '0');
    signal r_w : std_logic_vector(7 downto 0) := (others => '0');
begin
    p_ff : process (clk) is
    begin
        if rising_edge(clk) then
            r_y <= lo5 xor "01010";
            r_w <= wlo48(47 downto 40) xor wlo48(7 downto 0);
        end if;
    end process;

    p_comb : process (r_y, r_w) is
    begin
        y_lo <= r_y;
        w_lo <= r_w;
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity ds_half_drv is
    generic (
        MASK : std_logic_vector(16 downto 0)
    );
    port (
        clk  : in  std_logic;
        din  : in  std_logic_vector(16 downto 0);
        bit_o : out std_logic;
        vec_o : out std_logic_vector(16 downto 0)
    );
end entity;

architecture rtl of ds_half_drv is
    signal r_v : std_logic_vector(16 downto 0) := (others => '0');
begin
    p_ff : process (clk) is
    begin
        if rising_edge(clk) then
            r_v <= din xor MASK;
        end if;
    end process;

    p_comb : process (r_v) is
    begin
        bit_o <= r_v(0) xor r_v(1);
        vec_o <= r_v;
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity ds_full_cons is
    port (
        clk    : in  std_logic;
        bus12  : in  std_logic_vector(11 downto 0);
        wide96 : in  std_logic_vector(95 downto 0);
        pair_i : in  std_logic_vector(1 downto 0);
        vec34  : in  std_logic_vector(33 downto 0);
        gap_i  : in  std_logic_vector(1 downto 0);
        out_s  : out std_logic_vector(15 downto 0)
    );
end entity;

architecture rtl of ds_full_cons is
    signal r_o : std_logic_vector(15 downto 0) := (others => '0');
    signal c_o : std_logic_vector(15 downto 0);
begin
    p_comb : process (bus12, wide96, pair_i, vec34, gap_i) is
    begin
        c_o <= (bus12(11 downto 0) & pair_i & gap_i)
               xor (wide96(95 downto 88) & wide96(7 downto 0))
               xor vec34(15 downto 0)
               xor ("0" & vec34(33 downto 19));
    end process;

    p_ff : process (clk) is
    begin
        if rising_edge(clk) then
            r_o <= c_o;
        end if;
    end process;

    p_out : process (r_o) is
    begin
        out_s <= r_o;
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_island_direct_slice1 is
end entity;

architecture tb of vhdl_island_direct_slice1 is
    signal clk    : std_logic := '0';
    signal din    : std_logic_vector(11 downto 0) := (others => '0');
    signal d0     : std_logic_vector(16 downto 0) := (others => '0');
    signal d1     : std_logic_vector(16 downto 0) := (others => '0');
    signal bus12  : std_logic_vector(11 downto 0);
    signal wide96 : std_logic_vector(95 downto 0);
    signal pair_s : std_logic_vector(1 downto 0);
    signal vec34  : std_logic_vector(33 downto 0);
    signal gap_s  : std_logic_vector(1 downto 0) := "00";
    signal y_hi   : std_logic_vector(6 downto 0);
    signal y_lo   : std_logic_vector(4 downto 0);
    signal w_hi   : std_logic_vector(7 downto 0);
    signal w_lo   : std_logic_vector(7 downto 0);
    signal out_s  : std_logic_vector(15 downto 0);
begin
    u_src : entity work.ds_src
        port map (
            clk    => clk,
            din    => din,
            bus12  => bus12,
            wide96 => wide96,
            gap0   => gap_s(0)
        );

    -- Non-island behavioral driver on gap_s(1): leaves a partial gap
    p_gap1 : process is
    begin
        wait for 12 ns;
        gap_s(1) <= '1';
        wait for 20 ns;
        gap_s(1) <= '0';
        wait for 20 ns;
        gap_s(1) <= 'H';
        wait;
    end process;

    u_hi : entity work.ds_slice_hi
        port map (
            clk   => clk,
            hi7   => bus12(11 downto 5),
            whi48 => wide96(95 downto 48),
            y_hi  => y_hi,
            w_hi  => w_hi
        );

    u_lo : entity work.ds_slice_lo
        port map (
            clk   => clk,
            lo5   => bus12(4 downto 0),
            wlo48 => wide96(47 downto 0),
            y_lo  => y_lo,
            w_lo  => w_lo
        );

    u_p0 : entity work.ds_half_drv
        generic map (MASK => "01010101010101010")
        port map (
            clk   => clk,
            din   => d0,
            bit_o => pair_s(0),
            vec_o => vec34(16 downto 0)
        );

    u_p1 : entity work.ds_half_drv
        generic map (MASK => "10101010101010101")
        port map (
            clk   => clk,
            din   => d1,
            bit_o => pair_s(1),
            vec_o => vec34(33 downto 17)
        );

    u_cons : entity work.ds_full_cons
        port map (
            clk    => clk,
            bus12  => bus12,
            wide96 => wide96,
            pair_i => pair_s,
            vec34  => vec34,
            gap_i  => gap_s,
            out_s  => out_s
        );

    p_mon : process (y_hi, y_lo, w_hi, w_lo, out_s) is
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
            & " yh=" & to_string(y_hi)
            & " yl=" & to_string(y_lo)
            & " wh=" & to_string(w_hi)
            & " wl=" & to_string(w_lo)
            & " o=" & to_string(out_s);
    end process;

    p_stim : process is
    begin
        -- Phase 1: clean 0/1 values so speculative Mode A can promote
        for i in 1 to 12 loop
            din <= std_logic_vector(to_unsigned((i * 197) mod 4096, 12));
            d0  <= std_logic_vector(to_unsigned((i * 251) mod 131072, 17));
            d1  <= std_logic_vector(to_unsigned((i * 509) mod 131072, 17));
            wait for 5 ns;
            clk <= '1';
            wait for 5 ns;
            clk <= '0';
        end loop;

        -- Phase 2: force / release on sliced sub-range and multi-slice target
        din <= x"A5C";
        d0  <= "01100110011001100";
        d1  <= "10011001100110011";
        wait for 5 ns;
        pair_s(0) <= force '1';
        bus12(11 downto 5) <= force "1110001";
        clk <= '1';
        wait for 5 ns;
        clk <= '0';

        din <= x"3B7";
        d0  <= "11110000111100001";
        d1  <= "00001111000011110";
        wait for 5 ns;
        clk <= '1';
        wait for 5 ns;
        clk <= '0';

        pair_s(0) <= release;
        bus12(11 downto 5) <= release;
        wait for 5 ns;
        clk <= '1';
        wait for 5 ns;
        clk <= '0';

        -- Phase 3: 9-value std_logic propagation across sliced direct wires
        din <= "UXZHL-W01010";
        d0  <= "U01X10Z01H01L-W01";
        d1  <= "10W-L10H10Z01X10U";
        wait for 5 ns;
        clk <= '1';
        wait for 5 ns;
        clk <= '0';

        din <= x"5A5";
        d0  <= "00110011001100110";
        d1  <= "11001100110011001";
        wait for 5 ns;
        clk <= '1';
        wait for 5 ns;
        clk <= '0';

        wait for 10 ns;
        report "PASS vhdl_island_direct_slice1";
        wait;
    end process;
end architecture;
