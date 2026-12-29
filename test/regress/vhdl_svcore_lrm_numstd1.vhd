library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity lrm_b2_dut is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    en   : in  std_logic;
    meta : in  std_logic_vector(3 downto 0);
    qbr  : out integer
  );
end entity;

architecture rtl of lrm_b2_dut is
begin
  process(clk)
    variable tmp : integer;
  begin
    if rising_edge(clk) then
      if rst = '1' then
        qbr <= 0;
      else
        -- B2: Untaken branch with metavalue must NOT emit warning or demote
        tmp := 17;
        if en = '1' then
          tmp := to_integer(unsigned(meta));
        end if;
        qbr <= tmp;
      end if;
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity lrm_clean_dut is
  port (
    clk   : in  std_logic;
    rst   : in  std_logic;
    meta  : in  std_logic_vector(3 downto 0);
    s1    : in  std_logic;
    u_a   : in  unsigned(3 downto 0);
    u_b   : in  unsigned(3 downto 0);
    q01   : out std_logic_vector(3 downto 0);
    q01_1 : out std_logic_vector(3 downto 0);
    qx01  : out std_logic_vector(3 downto 0);
    qx01b : out std_logic;
    qmin  : out unsigned(3 downto 0);
    qmax  : out unsigned(3 downto 0);
    qeq   : out std_logic
  );
end entity;

architecture rtl of lrm_clean_dut is
begin
  process(clk)
    variable v01  : unsigned(3 downto 0);
    variable c_ok : boolean;
  begin
    if rising_edge(clk) then
      if rst = '1' then
        q01   <= (others => '0');
        q01_1 <= (others => '0');
        qx01  <= (others => '0');
        qx01b <= '0';
        qmin  <= (others => '0');
        qmax  <= (others => '0');
        qeq   <= '0';
      else
        -- C1: TO_01 (no IEEE warning) and TO_X01 ('U' -> 'X')
        v01 := to_01(unsigned(meta));
        q01 <= std_logic_vector(v01);
        q01_1 <= std_logic_vector(to_01(unsigned(meta), '1'));
        qx01 <= to_x01(meta);
        qx01b <= to_x01(s1);

        -- C5: MINIMUM / MAXIMUM propagate X when any operand has metaval
        qmin <= minimum(u_a, u_b);
        qmax <= maximum(u_a, u_b);

        -- C6: 1-bit compare preserves IEEE warning flag semantics
        c_ok := (u_a = u_b);
        if c_ok then
          qeq <= '1';
        else
          qeq <= '0';
        end if;
      end if;
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity lrm_warn_dut is
  port (
    clk   : in  std_logic;
    rst   : in  std_logic;
    go    : in  std_logic;
    iv_in : in  integer;
    u4    : in  unsigned(3 downto 0);
    q_tu  : out unsigned(7 downto 0);
    q_all1: out unsigned(7 downto 0);
    q_hi7 : out unsigned(6 downto 0);
    q_div : out unsigned(3 downto 0)
  );
end entity;

architecture rtl of lrm_warn_dut is
begin
  process(clk)
    variable v511 : unsigned(7 downto 0);
  begin
    if rising_edge(clk) then
      if rst = '1' then
        q_tu   <= (others => '0');
        q_all1 <= (others => '0');
        q_hi7  <= (others => '0');
        q_div  <= (others => '0');
      elsif go = '1' then
        -- C2: dynamic TO_UNSIGNED truncation warning (incl. all-1s & upper-bit extract)
        q_tu   <= to_unsigned(iv_in, 8);
        v511   := to_unsigned(iv_in + 211, 8);
        q_all1 <= v511;
        q_hi7  <= v511(7 downto 1);
        -- C3: INTEGER / UNSIGNED truncation warning
        q_div  <= 1000 / u4;
      end if;
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.std_logic_arith.all;

entity lrm_sla_dut is
  port (
    clk   : in  std_logic;
    rst   : in  std_logic;
    go    : in  std_logic;
    v4    : in  std_logic_vector(3 downto 0);
    q_ext : out std_logic_vector(7 downto 0);
    q_sxt : out std_logic_vector(7 downto 0);
    q_slv : out std_logic_vector(7 downto 0);
    q_shl : out std_logic_vector(3 downto 0);
    q_neg : out std_logic_vector(3 downto 0);
    q_abs : out std_logic_vector(3 downto 0)
  );
end entity;

architecture rtl of lrm_sla_dut is
begin
  process(clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        q_ext <= (others => '0');
        q_sxt <= (others => '0');
        q_slv <= (others => '0');
        q_shl <= (others => '0');
        q_neg <= (others => '0');
        q_abs <= (others => '0');
      elsif go = '1' then
        -- C4: STD_LOGIC_ARITH conversions/shifts/neg/abs with metaval -> all-'X'
        q_ext <= ext(v4, 8);
        q_sxt <= sxt(v4, 8);
        q_slv <= conv_std_logic_vector(unsigned(v4), 8);
        q_shl <= std_logic_vector(shl(unsigned(v4), conv_unsigned(1, 2)));
        q_neg <= -signed(v4);
        q_abs <= abs(signed(v4));
      end if;
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity lrm_ovf_dut is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    go   : in  std_logic;
    u32  : in  unsigned(31 downto 0);
    q_iv : out integer
  );
end entity;

architecture rtl of lrm_ovf_dut is
begin
  process(clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        q_iv <= 0;
      elsif go = '1' then
        -- C6: >= 32-bit unsigned overflow in TO_INTEGER
        q_iv <= to_integer(u32);
      end if;
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- P0-3: Comb guard survival when sig[0] is an unread local and for a
-- zero-write comb process carrying an assert/report guard.
entity lrm_grd_dut is
  port (
    clk      : in  std_logic;
    rst      : in  std_logic;
    go_g     : in  std_logic;
    g_iv     : in  integer;
    g_out    : out unsigned(3 downto 0)
  );
end entity;

architecture rtl of lrm_grd_dut is
  signal dead_sig : unsigned(3 downto 0) := (others => '0');
  signal live_sig : unsigned(3 downto 0) := (others => '0');
begin
  process (clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        g_out <= (others => '0');
      else
        g_out <= live_sig;
      end if;
    end if;
  end process;

  p_dead_s0 : process (go_g, g_iv)
  begin
    dead_sig <= (others => '0');
    live_sig <= (others => '0');
    if go_g = '1' then
      dead_sig <= "1010";
      live_sig <= to_unsigned(g_iv, 4);
    end if;
  end process;

  p_zero_wr : process (go_g)
  begin
    assert go_g /= '1' report "P0_3_ZW_ASSERT" severity warning;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use std.textio.all;

entity vhdl_svcore_lrm_numstd1 is
  generic (
    DO_OVF : boolean := false
  );
end entity;

architecture tb of vhdl_svcore_lrm_numstd1 is
  signal clk   : std_logic := '0';
  signal rst   : std_logic := '1';
  signal en    : std_logic := '0';
  signal go_w  : std_logic := '0';
  signal go_s  : std_logic := '0';
  signal go_o  : std_logic := '0';
  signal go_g  : std_logic := '0';
  signal g_iv  : integer := 1;
  signal g_out : unsigned(3 downto 0);
  signal meta  : std_logic_vector(3 downto 0) := "UUUU";
  signal s1    : std_logic := 'U';
  signal u_a   : unsigned(3 downto 0) := "0101";
  signal u_b   : unsigned(3 downto 0) := "0011";
  signal iv_in : integer := 42;
  signal u4    : unsigned(3 downto 0) := "0010";
  signal u32   : unsigned(31 downto 0) := x"0000002a";
  signal q01   : std_logic_vector(3 downto 0);
  signal q01_1 : std_logic_vector(3 downto 0);
  signal qx01  : std_logic_vector(3 downto 0);
  signal qx01b : std_logic;
  signal qmin  : unsigned(3 downto 0);
  signal qmax  : unsigned(3 downto 0);
  signal qbr   : integer;
  signal qeq   : std_logic;
  signal q_tu  : unsigned(7 downto 0);
  signal q_all1: unsigned(7 downto 0);
  signal q_hi7 : unsigned(6 downto 0);
  signal q_div : unsigned(3 downto 0);
  signal q_ext : std_logic_vector(7 downto 0);
  signal q_sxt : std_logic_vector(7 downto 0);
  signal q_slv : std_logic_vector(7 downto 0);
  signal q_shl : std_logic_vector(3 downto 0);
  signal q_neg : std_logic_vector(3 downto 0);
  signal q_abs : std_logic_vector(3 downto 0);
  signal q_iv  : integer;
  signal done  : boolean := false;
begin
  clk <= not clk after 5 ns when not done else '0';

  U_B2 : entity work.lrm_b2_dut
    port map (
      clk => clk, rst => rst, en => en, meta => meta, qbr => qbr
    );

  U_CLEAN : entity work.lrm_clean_dut
    port map (
      clk => clk, rst => rst, meta => meta, s1 => s1,
      u_a => u_a, u_b => u_b,
      q01 => q01, q01_1 => q01_1, qx01 => qx01, qx01b => qx01b,
      qmin => qmin, qmax => qmax, qeq => qeq
    );

  U_WARN : entity work.lrm_warn_dut
    port map (
      clk => clk, rst => rst, go => go_w, iv_in => iv_in, u4 => u4,
      q_tu => q_tu, q_all1 => q_all1, q_hi7 => q_hi7, q_div => q_div
    );

  U_SLA : entity work.lrm_sla_dut
    port map (
      clk => clk, rst => rst, go => go_s, v4 => meta,
      q_ext => q_ext, q_sxt => q_sxt, q_slv => q_slv,
      q_shl => q_shl, q_neg => q_neg, q_abs => q_abs
    );

  U_OVF : entity work.lrm_ovf_dut
    port map (
      clk => clk, rst => rst, go => go_o, u32 => u32, q_iv => q_iv
    );

  U_GRD : entity work.lrm_grd_dut
    port map (
      clk => clk, rst => rst, go_g => go_g, g_iv => g_iv, g_out => g_out
    );

  stim : process
    procedure tick is
    begin
      wait until rising_edge(clk);
      wait for 1 ns;
    end procedure;
    procedure show(tag : string) is
      variable l : line;
    begin
      write(l, tag);
      write(l, string'(" q01=") & to_string(q01));
      write(l, string'(" q01_1=") & to_string(q01_1));
      write(l, string'(" qx01=") & to_string(qx01));
      write(l, string'(" qx01b=") & to_string(qx01b));
      write(l, string'(" qmin=") & to_string(qmin));
      write(l, string'(" qmax=") & to_string(qmax));
      write(l, string'(" qbr=") & integer'image(qbr));
      write(l, string'(" qeq=") & to_string(qeq));
      write(l, string'(" qtu=") & to_string(q_tu));
      write(l, string'(" qa1=") & to_string(q_all1));
      write(l, string'(" qh7=") & to_string(q_hi7));
      write(l, string'(" qdiv=") & to_string(q_div));
      write(l, string'(" qext=") & to_string(q_ext));
      write(l, string'(" qsxt=") & to_string(q_sxt));
      write(l, string'(" qslv=") & to_string(q_slv));
      write(l, string'(" qshl=") & to_string(q_shl));
      write(l, string'(" qneg=") & to_string(q_neg));
      write(l, string'(" qabs=") & to_string(q_abs));
      write(l, string'(" qiv=") & integer'image(q_iv));
      write(l, string'(" gout=") & to_string(g_out));
      writeline(output, l);
    end procedure;
  begin
    tick;
    rst <= '0';

    -- Phase 1: clean checks (en='0' so metaval branch is untaken)
    meta <= "UUUU";
    s1   <= 'U';
    u_a  <= "0101";
    u_b  <= "0011";
    tick;
    show("P1");

    -- Phase 2: TO_X01("U01X") and MINIMUM/MAXIMUM with metaval
    meta <= "U01X";
    s1   <= '1';
    u_a  <= "UUUU";
    u_b  <= "0000";
    tick;
    show("P2");

    -- Phase 3: dynamic TO_UNSIGNED(300, 8) and 1000 / 2 truncation warnings
    iv_in <= 300;
    go_w  <= '1';
    u4    <= "0010";
    tick;
    go_w <= '0';
    show("P3");

    -- Phase 4: STD_LOGIC_ARITH conversions/shifts/neg/abs with metaval
    meta <= "U010";
    go_s <= '1';
    tick;
    go_s <= '0';
    show("P4");

    -- Phase 4b: P0-3 dead sig[0] + zero-write comb guard survival
    g_iv <= 42;
    go_g <= '1';
    tick;
    go_g <= '0';
    show("P4B");

    -- Phase 5: TO_INTEGER(x"80000000") overflow (when DO_OVF=true)
    if DO_OVF then
      u32  <= x"80000000";
      go_o <= '1';
      tick;
      go_o <= '0';
      show("P5");
    end if;

    report "PASS vhdl_svcore_lrm_numstd1" severity note;
    done <= true;
    wait;
  end process;
end architecture;
