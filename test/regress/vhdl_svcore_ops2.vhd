library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_ops2_dut is
  port (
    clk    : in  std_logic;
    u8_i   : in  unsigned(7 downto 0);
    u16_i  : in  unsigned(15 downto 0);
    u7_i   : in  unsigned(7 downto 0);
    nat_i  : in  natural;
    bv_i   : in  bit_vector(7 downto 0);
    sib_i  : in  unsigned(7 downto 0);
    udiv_o : out unsigned(7 downto 0);
    umod_o : out unsigned(7 downto 0);
    d256_o : out unsigned(7 downto 0);
    wmod_o : out unsigned(7 downto 0);
    usra_o : out unsigned(7 downto 0);
    bsla_o : out bit_vector(7 downto 0);
    sib_o  : out unsigned(7 downto 0)
  );
end entity;

architecture rtl of vhdl_ops2_dut is
begin
  process (clk)
  begin
    if rising_edge(clk) then
      udiv_o <= u8_i / nat_i;
      umod_o <= u8_i mod nat_i;
      d256_o <= u8_i / 256;
      wmod_o <= resize(u16_i mod u7_i, 8);
      usra_o <= unsigned'("10000000") sra 2;
      bsla_o <= bv_i sla 2;
      sib_o  <= sib_i;
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_ops2 is
end entity;

architecture tb of vhdl_svcore_ops2 is
  signal clk    : std_logic := '0';
  signal u8_i   : unsigned(7 downto 0) := to_unsigned(200, 8);
  signal u16_i  : unsigned(15 downto 0) := to_unsigned(300, 16);
  signal u7_i   : unsigned(7 downto 0) := to_unsigned(7, 8);
  signal nat_i  : natural := 10;
  signal bv_i   : bit_vector(7 downto 0) := "10000001";
  signal sib_i  : unsigned(7 downto 0) := x"11";
  signal udiv_o : unsigned(7 downto 0);
  signal umod_o : unsigned(7 downto 0);
  signal d256_o : unsigned(7 downto 0);
  signal wmod_o : unsigned(7 downto 0);
  signal usra_o : unsigned(7 downto 0);
  signal bsla_o : bit_vector(7 downto 0);
  signal sib_o  : unsigned(7 downto 0);
begin
  u_dut : entity work.vhdl_ops2_dut
    port map (
      clk    => clk,
      u8_i   => u8_i,
      u16_i  => u16_i,
      u7_i   => u7_i,
      nat_i  => nat_i,
      bv_i   => bv_i,
      sib_i  => sib_i,
      udiv_o => udiv_o,
      umod_o => umod_o,
      d256_o => d256_o,
      wmod_o => wmod_o,
      usra_o => usra_o,
      bsla_o => bsla_o,
      sib_o  => sib_o
    );

  stim : process
  begin
    -- Warm up and promote into VHDL core mode
    for i in 1 to 3 loop
      sib_i <= to_unsigned(16 + i, 8);
      clk <= '0'; wait for 5 ns;
      clk <= '1'; wait for 5 ns;
    end loop;
    report "T1 udiv=" & integer'image(to_integer(udiv_o))
      & " umod=" & integer'image(to_integer(umod_o))
      & " d256=" & integer'image(to_integer(d256_o))
      & " wmod=" & integer'image(to_integer(wmod_o))
      & " usra=" & integer'image(to_integer(usra_o))
      & " bsla=" & to_string(bsla_o)
      & " sib=" & integer'image(to_integer(sib_o));

    -- Dynamic natural divisor = 256 (must not truncate to 8-bit 0!)
    nat_i <= 256; sib_i <= x"22";
    clk <= '0'; wait for 5 ns;
    clk <= '1'; wait for 5 ns;
    report "T2 udiv=" & integer'image(to_integer(udiv_o))
      & " umod=" & integer'image(to_integer(umod_o))
      & " sib=" & integer'image(to_integer(sib_o));

    -- Same-delta clk <= '1' + div <= 0 (must demote cleanly, report error,
    -- and still sample sibling FF sib_o = 0x33)
    clk <= '0'; wait for 5 ns;
    nat_i <= 0; sib_i <= x"33"; clk <= '1';
    wait for 5 ns;
    report "T3 sib=" & integer'image(to_integer(sib_o));
    report "DONE";
    wait;
  end process;
end architecture;
