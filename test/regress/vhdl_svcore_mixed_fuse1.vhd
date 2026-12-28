library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package mf_types_pkg is
  type mf_pkt_t is record
    tag  : std_logic_vector(3 downto 0);
    data : std_logic_vector(7 downto 0);
    en   : std_logic;
  end record;
end package;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity mf_vhdl_leaf is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of mf_vhdl_leaf is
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

entity mf_vhdl_parent is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of mf_vhdl_parent is
  component mf_sv_leaf is
    port (
      clk  : in  std_logic;
      rst  : in  std_logic;
      din  : in  std_logic_vector(7 downto 0);
      dout : out std_logic_vector(7 downto 0)
    );
  end component;

  signal sv_q : std_logic_vector(7 downto 0) := (others => '0');
begin
  u_svl : mf_sv_leaf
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

-- 3-layer sandwich middle: VHDL wrapping SV leaf (inside SV top)
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity mf_vhdl_mid_sv is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of mf_vhdl_mid_sv is
  component mf_sv_leaf is
    port (
      clk  : in  std_logic;
      rst  : in  std_logic;
      din  : in  std_logic_vector(7 downto 0);
      dout : out std_logic_vector(7 downto 0)
    );
  end component;

  signal mid_q : std_logic_vector(7 downto 0) := (others => '0');
begin
  u_svl : mf_sv_leaf
    port map (
      clk  => clk,
      rst  => rst,
      din  => din,
      dout => mid_q
    );

  process (clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        dout <= (others => '0');
      else
        dout <= std_logic_vector(unsigned(mid_q) + 3);
      end if;
    end if;
  end process;
end architecture;

-- 3-layer sandwich outer: VHDL -> SV -> VHDL
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity mf_vh_s_vh is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of mf_vh_s_vh is
  component mf_sv_mid_vh is
    port (
      clk  : in  std_logic;
      rst  : in  std_logic;
      din  : in  std_logic_vector(7 downto 0);
      dout : out std_logic_vector(7 downto 0)
    );
  end component;

  signal mid_q : std_logic_vector(7 downto 0) := (others => '0');
begin
  u_mid : mf_sv_mid_vh
    port map (
      clk  => clk,
      rst  => rst,
      din  => din,
      dout => mid_q
    );

  process (clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        dout <= (others => '0');
      else
        dout <= mid_q xor x"a5";
      end if;
    end if;
  end process;
end architecture;

-- Composite record port across SV <-> VHDL
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.mf_types_pkg.all;

entity mf_vhdl_rec_dut is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    pin  : in  mf_pkt_t;
    pout : out mf_pkt_t
  );
end entity;

architecture rtl of mf_vhdl_rec_dut is
begin
  process (clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        pout.tag  <= (others => '0');
        pout.data <= (others => '0');
        pout.en   <= '0';
      elsif pin.en = '1' then
        pout.tag  <= std_logic_vector(unsigned(pin.tag) + 1);
        pout.data <= pin.data xor x"3c";
        pout.en   <= '1';
      else
        pout.en   <= '0';
      end if;
    end if;
  end process;
end architecture;

-- Ineligible real-valued VHDL sibling for coexistence cutout test
entity mf_vhdl_real_cut is
  port (
    x : in  integer;
    y : out integer
  );
end entity;

architecture rtl of mf_vhdl_real_cut is
begin
  y <= integer(real(x) * 0.5);
end architecture;
