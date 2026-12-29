-- Regression test for Stage 0 Drop 2A:
--   * Bug C1: port_cutout interior does not taint parent promotion
--   * Surgical retry cutouts (Case A: failing leaf, Case B: lvff leaf)
--   * Bug L1: const-branch T_IF inside unrolled loop (no false latch / OOB)
--   * Bug L3a: const-guarded async reset (false and true)
--   * Bug L3b: rising_edge(clk) and en = '1'
--   * Constant-width dynamic slice read & write (downto and to)
--   * 1-field record var & signal
--   * T_WHILE log2 + string compareNoCase const-eval + unconstrained generic 'length
--   * VHDL-2008 "??" (including 'H') and composite record '=' / '/='
--   * Exhaustive bounded-int case (no others, no false latch)

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package drop2a_pkg is
  type rec1_t is record
    v : std_logic_vector(7 downto 0);
  end record;

  type pair_t is record
    a : std_logic_vector(7 downto 0);
    b : std_logic_vector(3 downto 0);
  end record;

  function clog2_w(n : positive) return natural;
  function to_lower_ch(c : character) return character;
  function eq_nocase(a, b : string) return boolean;
end package;

package body drop2a_pkg is
  function clog2_w(n : positive) return natural is
    variable v : natural := n - 1;
    variable r : natural := 0;
  begin
    while v > 0 loop
      v := v / 2;
      r := r + 1;
    end loop;
    return r;
  end function;

  function to_lower_ch(c : character) return character is
  begin
    if c >= 'A' and c <= 'Z' then
      return character'val(character'pos(c) + 32);
    end if;
    return c;
  end function;

  function eq_nocase(a, b : string) return boolean is
  begin
    if a'length /= b'length then
      return false;
    end if;
    for i in a'range loop
      if to_lower_ch(a(i)) /= to_lower_ch(b(i - a'low + b'low)) then
        return false;
      end if;
    end loop;
    return true;
  end function;
end package body;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.drop2a_pkg.all;

-- Leaf that fails during lowering (not prescan): triggers Case A surgical cutout
entity drop2a_fail_leaf is
  port (
    clk  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    hi_i : in  integer range 0 to 7;
    lo_i : in  integer range 0 to 7;
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of drop2a_fail_leaf is
begin
  process (clk)
  begin
    if rising_edge(clk) then
      dout <= (others => '0');
      if hi_i >= lo_i then
        dout(hi_i - lo_i downto 0) <= din(hi_i downto lo_i);
      end if;
    end if;
  end process;
end architecture;

-- Leaf with clocked local variable FF (lvff=1): triggers Case B surgical cutout
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity drop2a_lvff_leaf is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    en   : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of drop2a_lvff_leaf is
begin
  process (clk)
    variable acc : unsigned(7 downto 0) := (others => '0');
  begin
    if rising_edge(clk) then
      if rst = '1' then
        acc := (others => '0');
      elsif en = '1' then
        acc := acc + unsigned(din);
      end if;
      dout <= std_logic_vector(acc);
    end if;
  end process;
end architecture;

-- Leaf with internal impure function / memory that becomes a port_cutout:
-- must NOT taint parent promotion (Bug C1).
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity drop2a_impure_leaf is
  port (
    clk  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of drop2a_impure_leaf is
  type prot_t is protected
    impure function bump(x : std_logic_vector(7 downto 0)) return std_logic_vector;
  end protected;
  type prot_t is protected body
    variable sv : unsigned(7 downto 0) := (others => '0');
    impure function bump(x : std_logic_vector(7 downto 0)) return std_logic_vector is
    begin
      sv := sv xor unsigned(x);
      return std_logic_vector(sv);
    end function;
  end protected body;
  shared variable st : prot_t;
begin
  process (clk)
  begin
    if rising_edge(clk) then
      dout <= st.bump(din);
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.drop2a_pkg.all;

entity drop2a_dut is
  generic (
    G_ASYNC_RST : boolean := false;
    G_DIR       : string  := "LEFT";
    G_DEPTH     : positive := 16
  );
  port (
    clk       : in  std_logic;
    rst_n     : in  std_logic;
    en        : in  std_logic;
    word_i    : in  integer range 0 to 3;
    sh_sel    : in  integer range 0 to 3;
    din       : in  std_logic_vector(7 downto 0);
    hi_i      : in  integer range 0 to 7;
    lo_i      : in  integer range 0 to 7;
    out_main  : out std_logic_vector(7 downto 0);
    out_asc   : out std_logic_vector(7 downto 0);
    out_fail  : out std_logic_vector(7 downto 0);
    out_lvff  : out std_logic_vector(7 downto 0);
    out_imp   : out std_logic_vector(7 downto 0);
    out_meta  : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of drop2a_dut is
  constant C_LOG_W : natural := clog2_w(G_DEPTH);
  constant C_IS_LEFT : boolean := eq_nocase(G_DIR, "left");
  signal bus_dn : std_logic_vector(31 downto 0) := (others => '0');
  signal bus_up : std_logic_vector(0 to 31) := (others => '0');
  signal r1_sig : rec1_t := (v => (others => '0'));
  signal p_cur  : pair_t := (a => (others => '0'), b => (others => '0'));
  signal p_ref  : pair_t := (a => x"5A", b => x"3");
  signal arst_q : std_logic_vector(7 downto 0) := (others => '0');
  signal en_q   : std_logic_vector(7 downto 0) := (others => '0');
  signal case_q : std_logic_vector(7 downto 0) := (others => '0');
  signal loop_q : std_logic_vector(7 downto 0) := (others => '0');
begin
  u_fail : entity work.drop2a_fail_leaf
    port map (
      clk  => clk,
      din  => din,
      hi_i => hi_i,
      lo_i => lo_i,
      dout => out_fail
    );

  u_lvff : entity work.drop2a_lvff_leaf
    port map (
      clk  => clk,
      rst  => not rst_n,
      en   => en,
      din  => din,
      dout => out_lvff
    );

  u_imp : entity work.drop2a_impure_leaf
    port map (
      clk  => clk,
      din  => din,
      dout => out_imp
    );

  -- Bug L3a: const-guarded async reset
  p_arst : process (clk, rst_n)
  begin
    if G_ASYNC_RST and rst_n = '0' then
      arst_q <= x"A5";
    elsif rising_edge(clk) then
      if not G_ASYNC_RST and rst_n = '0' then
        arst_q <= x"5A";
      elsif en = '1' then
        arst_q <= din;
      end if;
    end if;
  end process;

  -- Bug L3b: rising_edge(clk) and en = '1'
  p_en : process (clk)
    variable r1v : rec1_t := (v => (others => '0'));
  begin
    if rising_edge(clk) and en = '1' then
      if C_IS_LEFT then
        en_q <= std_logic_vector(shift_left(unsigned(din), 1));
      else
        en_q <= std_logic_vector(shift_right(unsigned(din), 1));
      end if;
      r1v := (v => din);
      r1_sig <= r1v;
      p_cur <= (a => din, b => din(3 downto 0));
    end if;
  end process;

  -- Dynamic constant-width slices (downto & to)
  p_slice : process (clk)
    variable idx_v : integer range 0 to 3;
  begin
    if rising_edge(clk) then
      idx_v := word_i;
      if rst_n = '0' then
        bus_dn <= x"00000000";
        bus_up <= x"00000000";
      elsif en = '1' then
        bus_dn(idx_v * 8 + 7 downto idx_v * 8) <= din;
        bus_up(idx_v * 8 to idx_v * 8 + 7) <= not din;
      end if;
    end if;
  end process;

  -- Bug L1: const-branch T_IF inside unrolled loop (no false latch / OOB)
  p_loop : process (all)
    variable tmp : std_logic_vector(7 downto 0);
  begin
    for i in 0 to 7 loop
      if i < C_LOG_W then
        tmp(i) := din(i);
      elsif i >= 8 then
        tmp(i) := din(i + 1); -- dead branch OOB must never be lowered!
      else
        tmp(i) := '0';
      end if;
    end loop;
    loop_q <= tmp;
  end process;

  -- Exhaustive bounded-int case (no others, no false latch)
  p_case : process (all)
    variable cv : std_logic_vector(7 downto 0);
  begin
    case sh_sel is
      when 0 => cv := din;
      when 1 => cv := din xor x"0F";
      when 2 => cv := din xor x"F0";
      when 3 => cv := not din;
    end case;
    case_q <= cv;
  end process;

  -- VHDL-2008 "??" + composite record '=' / '/='
  out_main <= bus_dn(word_i * 8 + 7 downto word_i * 8);
  out_asc  <= bus_up(word_i * 8 to word_i * 8 + 7);
  out_meta <= arst_q xor en_q xor r1_sig.v xor loop_q xor case_q
              when (?? en) or (?? std_ulogic'('H'))
              else x"FF" when (p_cur = p_ref)
              else x"11" when (p_cur /= p_ref)
              else x"00";
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_drop2a1 is
end entity;

architecture tb of vhdl_svcore_drop2a1 is
  signal clk      : std_logic := '0';
  signal rst_n    : std_logic := '0';
  signal en       : std_logic := '0';
  signal word_i   : integer range 0 to 3 := 0;
  signal sh_sel   : integer range 0 to 3 := 0;
  signal din      : std_logic_vector(7 downto 0) := (others => '0');
  signal hi_i     : integer range 0 to 7 := 3;
  signal lo_i     : integer range 0 to 7 := 0;
  signal om0, oa0, of0, ol0, oi0, ox0 : std_logic_vector(7 downto 0);
  signal om1, oa1, of1, ol1, oi1, ox1 : std_logic_vector(7 downto 0);
begin
  -- G_ASYNC_RST = false
  u_dut0 : entity work.drop2a_dut
    generic map (G_ASYNC_RST => false, G_DIR => "LEFT", G_DEPTH => 16)
    port map (clk, rst_n, en, word_i, sh_sel, din, hi_i, lo_i,
              om0, oa0, of0, ol0, oi0, ox0);

  -- G_ASYNC_RST = true
  u_dut1 : entity work.drop2a_dut
    generic map (G_ASYNC_RST => true, G_DIR => "right", G_DEPTH => 16)
    port map (clk, rst_n, en, word_i, sh_sel, din, hi_i, lo_i,
              om1, oa1, of1, ol1, oi1, ox1);

  process
    procedure tick is
    begin
      clk <= '0'; wait for 5 ns;
      clk <= '1'; wait for 5 ns;
    end procedure;
  begin
    rst_n <= '0'; en <= '0'; din <= x"12";
    tick; tick;
    rst_n <= '1'; en <= '1';
    for cyc in 0 to 7 loop
      word_i <= cyc mod 4;
      sh_sel <= cyc mod 4;
      hi_i   <= 4 + (cyc mod 4);
      lo_i   <= cyc mod 4;
      din    <= std_logic_vector(to_unsigned(cyc * 17 + 16#5A#, 8));
      if cyc = 3 then
        en <= '0';
      else
        en <= '1';
      end if;
      tick;
      report "CYC=" & integer'image(cyc)
        & " m0=" & to_hstring(om0) & " a0=" & to_hstring(oa0)
        & " f0=" & to_hstring(of0) & " l0=" & to_hstring(ol0)
        & " i0=" & to_hstring(oi0) & " x0=" & to_hstring(ox0)
        & " m1=" & to_hstring(om1) & " a1=" & to_hstring(oa1)
        & " f1=" & to_hstring(of1) & " l1=" & to_hstring(ol1)
        & " i1=" & to_hstring(oi1) & " x1=" & to_hstring(ox1);
    end loop;
    report "PASS vhdl_svcore_drop2a1";
    wait;
  end process;
end architecture;
