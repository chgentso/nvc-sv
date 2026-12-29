library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity mat_fifo is
  generic (DEPTH : positive := 8);
  port (
    clk       : in  std_logic;
    rst_n     : in  std_logic;
    in_valid  : in  std_logic;
    in_data   : in  std_logic_vector(7 downto 0);
    out_valid : out std_logic;
    out_data  : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of mat_fifo is
  signal r     : std_logic_vector(7 downto 0) := (others => '0');
  signal vld   : std_logic := '0';
  signal grant : std_logic_vector(1 downto 0);
begin
  grant     <= "01" when in_valid = '1' else "00";
  out_valid <= vld;
  out_data  <= r;

  storage : process (clk)
  begin
    if rising_edge(clk) then
      if rst_n = '0' then
        r   <= (others => '0');
        vld <= '0';
      elsif in_valid = '1' then
        r   <= in_data;
        vld <= '1';
      end if;
    end if;
  end process;

  -- Observer processes materialise VHDL signals (cm->decl == NULL in svcore)
  -- and add ancestor blocks (including the VHDL shim) to cutout_shells.
  check_grant : process (grant)
  begin
    assert grant /= "11" report "impossible grant" severity failure;
  end process;

  check_clk : process (clk)
  begin
    if rising_edge(clk) and rst_n = '1' then
      assert not (vld = '1' and r = "XXXXXXXX") report "bad data" severity error;
    end if;
  end process;
end architecture;
