library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity fast_drv_sub is
    port (
        a     : in  std_logic_vector(7 downto 0);
        b     : in  std_ulogic_vector(7 downto 0);
        y_res : out std_logic_vector(7 downto 0);
        y_unr : out std_ulogic_vector(7 downto 0)
    );
end entity;

architecture rtl of fast_drv_sub is
begin
    p_sub : process (a, b) is
    begin
        y_res <= a xor x"5A";
        y_unr <= b xor x"A5";
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_fast_driver_ident1 is
end entity;

architecture tb of vhdl_fast_driver_ident1 is
    -- Custom non-identity resolution function (always forces bit 0 to '1')
    function non_ident_res(s : std_ulogic_vector) return std_ulogic is
    begin
        if s'length = 0 then
            return 'U';
        end if;
        if s(s'low) = '0' then
            return 'L';
        else
            return s(s'low);
        end if;
    end function;

    subtype non_ident_sl is non_ident_res std_ulogic;

    signal s_sl   : std_logic := '0';
    signal s_slv  : std_logic_vector(7 downto 0) := x"00";
    signal s_ulv  : std_ulogic_vector(7 downto 0) := x"00";
    signal p_res  : std_logic_vector(7 downto 0);
    signal p_unr  : std_ulogic_vector(7 downto 0);
    signal s_2src : std_logic := 'Z';
    signal s_bus  : std_logic bus := '0';
    signal s_reg  : std_logic register := '1';
    signal s_grd  : boolean := true;
    signal s_ni   : non_ident_sl := '0';
    signal s_dly  : std_logic_vector(3 downto 0) := x"0";
begin
    u_sub : entity work.fast_drv_sub
        port map (
            a     => s_slv,
            b     => s_ulv,
            y_res => p_res,
            y_unr => p_unr
        );

    -- Second driver on s_2src (must fall back from 1-source fast path)
    p_drv2 : process is
    begin
        s_2src <= 'Z';
        wait for 10 ns;
        s_2src <= '0';
        wait for 10 ns;
        s_2src <= 'Z';
        wait;
    end process;

    -- Guarded bus & register signals for null-transaction disconnect fallback
    b_grd : block (s_grd) is
    begin
        s_bus <= guarded s_sl;
        s_reg <= guarded s_sl;
    end block;

    p_stim : process is
    begin
        -- 1. Single-source zero-delay fast driver updates (identity-resolved & unresolved)
        s_sl  <= '1';
        s_slv <= x"12";
        s_ulv <= x"34";
        s_2src <= '1';
        s_ni  <= '0';
        s_dly <= x"A" after 2 ns;
        wait for 0 ns;
        wait for 0 ns;
        assert s_sl = '1' report "s_sl step1" severity failure;
        assert s_slv = x"12" report "s_slv step1" severity failure;
        assert s_ulv = x"34" report "s_ulv step1" severity failure;
        assert p_res = (x"12" xor x"5A") report "p_res step1" severity failure;
        assert p_unr = (x"34" xor x"A5") report "p_unr step1" severity failure;
        assert s_2src = '1' report "s_2src step1" severity failure;
        assert s_ni = 'L' report "non_ident_res step1" severity failure;

        -- 2. Force & release on 1-source identity-resolved signal
        s_slv <= force x"FF";
        wait for 0 ns;
        assert s_slv = x"FF" report "s_slv forced" severity failure;
        s_slv <= x"77";
        wait for 0 ns;
        assert s_slv = x"FF" report "s_slv stays forced" severity failure;
        s_slv <= release;
        wait for 0 ns;
        assert s_slv = x"77" report "s_slv released" severity failure;
        wait for 0 ns;
        assert p_res = (x"77" xor x"5A") report "p_res after release" severity failure;

        -- 3. Non-zero delay transaction
        wait for 5 ns;
        assert s_dly = x"A" report "s_dly after 2ns" severity failure;

        -- 4. Disconnect via guarded null transaction
        s_grd <= false;
        wait for 1 ns;
        assert s_reg = '1' report "s_reg holds value on disconnect" severity failure;
        s_grd <= true;
        s_sl <= '0';
        wait for 1 ns;
        assert s_bus = '0' report "s_bus reconnect" severity failure;
        assert s_reg = '0' report "s_reg reconnect" severity failure;

        -- 5. Multi-source conflict ('1' + '0' => 'X')
        wait for 5 ns;
        assert s_2src = 'X' report "s_2src conflict" severity failure;
        wait for 10 ns;
        assert s_2src = '1' report "s_2src resolved back to 1" severity failure;

        report "PASS vhdl_fast_driver_ident1";
        wait;
    end process;
end architecture;
