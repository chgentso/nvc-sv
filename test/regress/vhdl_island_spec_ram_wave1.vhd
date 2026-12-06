library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- Non-8-bit RAM (16-bit ordinary 2D and 32-bit sparse RAM) with whole-row
-- and byte-enable writes, plus async and registered read ports.
entity ram_wide_e is
    generic (
        DEPTH : positive;
        WIDTH : positive
    );
    port (
        clk, we, wb : in std_logic;
        be          : in std_logic_vector(WIDTH / 8 - 1 downto 0);
        wa, ra      : in natural range 0 to DEPTH - 1;
        d           : in std_logic_vector(WIDTH - 1 downto 0);
        q, qr       : out std_logic_vector(WIDTH - 1 downto 0)
    );
end entity;

architecture rtl of ram_wide_e is
    type mem_t is array (0 to DEPTH - 1) of std_logic_vector(WIDTH - 1 downto 0);
    signal mem : mem_t;
    signal cnt : unsigned(WIDTH - 1 downto 0) := (others => '0');
begin
    process (clk) is
    begin
        if rising_edge(clk) then
            cnt <= cnt + 1;
            if we = '1' then
                mem(wa) <= d;
            end if;
            if wb = '1' then
                for i in 0 to WIDTH / 8 - 1 loop
                    if be(i) = '1' then
                        mem(wa)(8 * i + 7 downto 8 * i) <= d(8 * i + 7 downto 8 * i);
                    end if;
                end loop;
            end if;
            qr <= mem(ra) xor std_logic_vector(cnt);
        end if;
    end process;
    q <= mem(ra);
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_island_spec_ram_wave1 is end entity;

architecture test of vhdl_island_spec_ram_wave1 is
    signal clk, we, wb : std_logic := '0';
    signal be16 : std_logic_vector(1 downto 0) := "00";
    signal be32 : std_logic_vector(3 downto 0) := "0000";
    signal wa16, ra16 : natural range 0 to 3 := 0;
    signal wa32, ra32 : natural range 0 to 63 := 0;
    signal d16 : std_logic_vector(15 downto 0) := (others => '0');
    signal d32 : std_logic_vector(31 downto 0) := (others => '0');
    signal q16, qr16 : std_logic_vector(15 downto 0);
    signal q32, qr32 : std_logic_vector(31 downto 0);
begin
    -- 4 x 16 bits: ordinary 2D signal with RT_ISIG_SPEC_ROWF
    u_r16 : entity work.ram_wide_e
        generic map ( DEPTH => 4, WIDTH => 16 )
        port map ( clk, we, wb, be16, wa16, ra16, d16, q16, qr16 );

    -- 64 x 32 bits: sparse RAM with RT_ISIG_SPEC_ROWF (nwords*8 = 8 != width = 32)
    u_r32 : entity work.ram_wide_e
        generic map ( DEPTH => 64, WIDTH => 32 )
        port map ( clk, we, wb, be32, wa32, ra32, d32, q32, qr32 );

    stim : process is
        procedure tick is
        begin
            clk <= '1';
            wait for 5 ns;
            clk <= '0';
            wait for 5 ns;
        end procedure;
    begin
        for k in 0 to 299 loop
            d16 <= std_logic_vector(to_unsigned((k * 257 + 19) mod 65536, 16));
            d32 <= std_logic_vector(to_unsigned(k * 65537 + 12345, 32));
            we <= '0';
            wb <= '0';
            be16 <= "00";
            be32 <= "0000";
            case k is
                when 2 =>
                    we <= '1'; wa16 <= 0; wa32 <= 0;
                when 3 =>
                    we <= '1'; wa16 <= 1; wa32 <= 17;
                when 5 =>
                    wb <= '1'; be16 <= "01"; be32 <= "0101";
                    wa16 <= 2; wa32 <= 5;
                when 7 =>
                    we <= '1'; wa16 <= 3; wa32 <= 42;
                    d16 <= "1010X10100111100";
                    d32 <= "1010X10100111100111100000101X010";
                when 100 =>
                    we <= '1'; wa16 <= 3; wa32 <= 42;
                when 120 =>
                    wb <= '1'; be16 <= "10"; be32 <= "1010";
                    wa16 <= 2; wa32 <= 5;
                when 130 =>
                    we <= '1'; wa16 <= 2; wa32 <= 5;
                when 200 =>
                    we <= '1'; wa16 <= 0; wa32 <= 19;
                when 210 =>
                    wb <= '1'; be16 <= "11"; be32 <= "1111";
                    wa16 <= 1; wa32 <= 17;
                when others =>
                    null;
            end case;

            if k = 1 or (k >= 40 and k < 43) or k = 122 then
                ra16 <= 2; ra32 <= 5;
            elsif k = 60 or k = 61 then
                ra16 <= 3; ra32 <= 42;
            elsif k = 80 then
                ra16 <= 2; ra32 <= 33;  -- unwritten row in sparse RAM
            elsif k mod 2 = 0 then
                ra16 <= 0; ra32 <= 0;
            else
                ra16 <= 1; ra32 <= 17;
            end if;

            tick;
            report integer'image(k)
                & " q16=" & to_string(q16) & " qr16=" & to_string(qr16)
                & " q32=" & to_string(q32) & " qr32=" & to_string(qr32);
        end loop;
        wait;
    end process;
end architecture;
