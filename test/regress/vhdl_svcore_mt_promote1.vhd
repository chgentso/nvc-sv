-- Multi-threaded (--threads=4) promote -> demote -> re-promote stress test
-- with >= 24 independent FF banks and >= 32 combinational steps so reg->mt
-- is active, plus output shadow value reuse across Mode-B / Mode-A transitions.

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity mt_bank_lane is
  generic (
    SEED : natural := 1
  );
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    en   : in  std_logic;
    din  : in  std_logic_vector(15 downto 0);
    dout : out std_logic_vector(15 downto 0)
  );
end entity;

architecture rtl of mt_bank_lane is
  signal r0, r1 : unsigned(15 downto 0) := to_unsigned(SEED, 16);
  signal c0, c1 : unsigned(15 downto 0);
begin
  c0 <= (r0 rol 1) xor unsigned(din);
  c1 <= (r1 + c0) xor to_unsigned(SEED * 17, 16);
  process (clk) is
  begin
    if rising_edge(clk) then
      if rst = '1' then
        r0 <= to_unsigned(SEED, 16);
        r1 <= to_unsigned(SEED * 3, 16);
      elsif en = '1' then
        r0 <= c0 + 1;
        r1 <= c1;
      end if;
    end if;
  end process;
  dout <= std_logic_vector(r0 xor r1);
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_mt_promote1_dut is
  port (
    clk   : in  std_logic;
    rst   : in  std_logic;
    en    : in  std_logic;
    din   : in  std_logic_vector(15 downto 0);
    dout  : out std_logic_vector(15 downto 0);
    flag  : out std_logic
  );
end entity;

architecture rtl of vhdl_svcore_mt_promote1_dut is
  type vec_arr_t is array (0 to 23) of std_logic_vector(15 downto 0);
  signal lane_out : vec_arr_t;
  signal acc      : vec_arr_t;
begin
  gen_lanes : for i in 0 to 23 generate
    u_lane : entity work.mt_bank_lane
      generic map (SEED => i + 1)
      port map (
        clk  => clk,
        rst  => rst,
        en   => en,
        din  => din,
        dout => lane_out(i)
      );
  end generate;

  acc(0) <= lane_out(0);
  gen_xor : for i in 1 to 23 generate
    acc(i) <= acc(i - 1) xor lane_out(i);
  end generate;

  dout <= acc(23);
  flag <= '1' when unsigned(din) < to_unsigned(16, 16) else '0';
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_mt_promote1_tb is end entity;

architecture sim of vhdl_svcore_mt_promote1_tb is
  signal clk  : std_logic := '0';
  signal rst  : std_logic := '1';
  signal en   : std_logic := '1';
  signal din  : std_logic_vector(15 downto 0) := x"0005";
  signal dout : std_logic_vector(15 downto 0);
  signal flag : std_logic;
begin
  u_dut : entity work.vhdl_svcore_mt_promote1_dut
    port map (clk, rst, en, din, dout, flag);

  stim : process is
    procedure tick is
    begin
      wait for 5 ns; clk <= '1';
      wait for 5 ns; clk <= '0';
    end procedure;
  begin
    -- Reset + first promotion window (20 cycles)
    tick; tick;
    rst <= '0';
    for i in 1 to 20 loop
      din <= std_logic_vector(to_unsigned((i * 13 + 7) mod 65536, 16));
      tick;
    end loop;
    report "P1 dout=" & to_hstring(dout) & " flag=" & std_logic'image(flag);

    -- Demote via 'X' on din (while en='0' so FFs hold, testing pub_sh_ok & MT presample)
    en  <= '0';
    din <= (others => 'X');
    tick;
    report "X1 dout=" & to_hstring(dout) & " flag=" & std_logic'image(flag);

    -- Recover & re-promote (20 cycles)
    en  <= '1';
    din <= x"0005";
    for i in 1 to 20 loop
      din <= std_logic_vector(to_unsigned((i * 29 + 3) mod 65536, 16));
      tick;
    end loop;
    report "P2 dout=" & to_hstring(dout) & " flag=" & std_logic'image(flag);

    -- Second demote via 'U' + reset + re-promote
    din <= (others => 'U');
    tick;
    report "U1 dout=" & to_hstring(dout) & " flag=" & std_logic'image(flag);

    rst <= '1'; din <= x"0005"; tick;
    rst <= '0';
    for i in 1 to 15 loop
      din <= std_logic_vector(to_unsigned((i * 7 + 1) mod 65536, 16));
      tick;
    end loop;
    report "P3 dout=" & to_hstring(dout) & " flag=" & std_logic'image(flag);
    wait;
  end process;
end architecture;
