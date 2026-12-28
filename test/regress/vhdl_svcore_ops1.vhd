library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_ops1_dut is
  port (
    clk   : in  std_logic;
    a_i   : in  signed(7 downto 0);
    b_i   : in  signed(7 downto 0);
    u_i   : in  unsigned(7 downto 0);
    sh_i  : in  integer range -16 to 16;
    mod_o : out signed(7 downto 0);
    rem_o : out signed(7 downto 0);
    abs_o : out signed(7 downto 0);
    rol_o : out unsigned(7 downto 0);
    ror_o : out unsigned(7 downto 0);
    sll_o : out unsigned(7 downto 0);
    srl_o : out unsigned(7 downto 0);
    div_o : out signed(7 downto 0)
  );
end entity;

architecture rtl of vhdl_ops1_dut is
begin
  process (clk)
  begin
    if rising_edge(clk) then
      mod_o <= a_i mod b_i;
      rem_o <= a_i rem b_i;
      abs_o <= abs a_i;
      rol_o <= u_i rol sh_i;
      ror_o <= u_i ror sh_i;
      sll_o <= u_i sll sh_i;
      srl_o <= u_i srl sh_i;
      div_o <= a_i / b_i;
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_ops1 is
end entity;

architecture tb of vhdl_svcore_ops1 is
  signal clk   : std_logic := '0';
  signal a_i   : signed(7 downto 0) := to_signed(-7, 8);
  signal b_i   : signed(7 downto 0) := to_signed(4, 8);
  signal u_i   : unsigned(7 downto 0) := x"a5";
  signal sh_i  : integer range -16 to 16 := 2;
  signal mod_o : signed(7 downto 0);
  signal rem_o : signed(7 downto 0);
  signal abs_o : signed(7 downto 0);
  signal rol_o : unsigned(7 downto 0);
  signal ror_o : unsigned(7 downto 0);
  signal sll_o : unsigned(7 downto 0);
  signal srl_o : unsigned(7 downto 0);
  signal div_o : signed(7 downto 0);
begin
  u_dut : entity work.vhdl_ops1_dut
    port map (
      clk   => clk,
      a_i   => a_i,
      b_i   => b_i,
      u_i   => u_i,
      sh_i  => sh_i,
      mod_o => mod_o,
      rem_o => rem_o,
      abs_o => abs_o,
      rol_o => rol_o,
      ror_o => ror_o,
      sll_o => sll_o,
      srl_o => srl_o,
      div_o => div_o
    );

  stim : process
    procedure tick(tag : string) is
    begin
      clk <= '0'; wait for 5 ns;
      clk <= '1'; wait for 5 ns;
      report tag
        & " mod=" & integer'image(to_integer(mod_o))
        & " rem=" & integer'image(to_integer(rem_o))
        & " abs=" & integer'image(to_integer(abs_o))
        & " rol=" & integer'image(to_integer(rol_o))
        & " ror=" & integer'image(to_integer(ror_o))
        & " sll=" & integer'image(to_integer(sll_o))
        & " srl=" & integer'image(to_integer(srl_o))
        & " div=" & integer'image(to_integer(div_o));
    end procedure;
  begin
    -- (-7) mod 4 = 1, (-7) rem 4 = -3
    a_i <= to_signed(-7, 8); b_i <= to_signed(4, 8); sh_i <= 2;
    tick("T1");
    -- 7 mod (-4) = -1, 7 rem (-4) = 3
    a_i <= to_signed(7, 8); b_i <= to_signed(-4, 8); sh_i <= -2;
    tick("T2");
    -- (-7) mod (-4) = -3, (-7) rem (-4) = -3
    a_i <= to_signed(-7, 8); b_i <= to_signed(-4, 8); sh_i <= 0;
    tick("T3");
    -- 7 mod 4 = 3, 7 rem 4 = 3
    a_i <= to_signed(7, 8); b_i <= to_signed(4, 8); sh_i <= 9;
    tick("T4");
    -- div-by-zero: clean demote/fallback matching reference exactly
    a_i <= to_signed(7, 8); b_i <= to_signed(0, 8); sh_i <= 1;
    tick("T5");
    report "DONE";
    wait;
  end process;
end architecture;
