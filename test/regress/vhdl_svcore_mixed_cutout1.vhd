library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity mc_vhdl_leaf is
  port (
    clk   : in  std_logic;
    rst   : in  std_logic;
    din   : in  std_logic_vector(7 downto 0);
    dout  : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of mc_vhdl_leaf is
begin
  process (clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        dout <= (others => '0');
      else
        dout <= std_logic_vector(unsigned(din) + 1);
      end if;
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity mc_vhdl_parent is
  port (
    clk   : in  std_logic;
    rst   : in  std_logic;
    din   : in  std_logic_vector(7 downto 0);
    dout  : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of mc_vhdl_parent is
  component mc_sv_child is
    port (
      clk  : in  std_logic;
      rst  : in  std_logic;
      din  : in  std_logic_vector(7 downto 0);
      dout : out std_logic_vector(7 downto 0)
    );
  end component;

  signal sv_q : std_logic_vector(7 downto 0) := (others => '0');
begin
  u_svc : mc_sv_child
    port map (
      clk  => clk,
      rst  => rst,
      din  => din,
      dout => sv_q
    );

  process (clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        dout <= (others => '0');
      else
        dout <= sv_q xor x"0f";
      end if;
    end if;
  end process;
end architecture;
