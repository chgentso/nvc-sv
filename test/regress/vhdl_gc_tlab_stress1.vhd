-- Stress test for VHDL DCE, mspace GC, LLVM JIT TLAB alloc/MACRO_TRIM,
-- deep delta loops, null ranges (0 downto 1), unconstrained ports, and
-- wide 192-bit vectors across --vhdl-engine=off / core / --wave.

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity wide_uncons_dut is
  port (
    clk      : in  std_logic;
    din      : in  std_logic_vector;
    null_in  : in  std_logic_vector(0 downto 1);
    dout     : out std_logic_vector;
    null_out : out std_logic_vector(0 downto 1)
  );
end entity;

architecture rtl of wide_uncons_dut is
  signal r0, r1 : std_logic_vector(din'range) := (others => '0');
begin
  assert null_in'length = 0 report "expected null range" severity failure;
  null_out <= null_in;

  process (clk) is
    variable tmp : unsigned(din'length - 1 downto 0);
  begin
    if rising_edge(clk) then
      tmp := unsigned(din) xor unsigned(r0);
      r0  <= std_logic_vector(tmp + 1);
      r1  <= std_logic_vector(unsigned(r0) xor unsigned(r1));
    end if;
  end process;

  dout <= r0 xor r1;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_gc_tlab_stress1 is end entity;

architecture sim of vhdl_gc_tlab_stress1 is
  constant W : natural := 192;
  signal clk   : std_logic := '0';
  signal din   : std_logic_vector(W - 1 downto 0) := (others => '0');
  signal dout  : std_logic_vector(W - 1 downto 0);
  signal n_in  : std_logic_vector(0 downto 1) := (others => '0');
  signal n_out : std_logic_vector(0 downto 1);

  -- Deep delta-cycle chain (32 stages) to stress delta scheduler + TLAB reclaim
  type stage_t is array (0 to 31) of unsigned(31 downto 0);
  signal dchain : stage_t := (others => (others => '0'));
  signal dseed  : unsigned(31 downto 0) := x"13579bdf";

  -- Transient array-returning functions to churn TLAB & mspace_gc
  function churn_one(h : string; k : natural) return natural is
    constant big : string := h & "_" & h & "_" & integer'image(k);
  begin
    return character'pos(big(1 + (k mod big'length)));
  end function;

  function churn_str(val : std_logic_vector; n : natural) return string is
    variable s   : string(1 to 16);
    variable h   : string(1 to val'length / 4) := to_hstring(val);
    variable acc : natural := 0;
  begin
    for k in 1 to n loop
      acc := (acc + churn_one(h, k)) mod 256;
    end loop;
    s := to_hstring(to_unsigned(acc, 64));
    return s(1 to 8) & h(1 to 8);
  end function;
begin
  u_dut : entity work.wide_uncons_dut
    port map (
      clk      => clk,
      din      => din,
      null_in  => n_in,
      dout     => dout,
      null_out => n_out
    );

  dchain(0) <= dseed;
  gen_delta : for i in 1 to 31 generate
    dchain(i) <= (dchain(i - 1) rol 1) xor to_unsigned(i * 17, 32);
  end generate;

  stim : process is
    variable digest : unsigned(63 downto 0) := x"0123456789abcdef";
    variable tag    : string(1 to 16);
  begin
    for cyc in 0 to 40 loop
      dseed <= dseed + to_unsigned(cyc * 31 + 7, 32);
      din   <= std_logic_vector(to_unsigned(cyc * 13 + 5, 64)) &
               std_logic_vector(dchain(31)) &
               std_logic_vector(digest) &
               std_logic_vector(dchain(15));
      wait for 5 ns;
      clk <= '1';
      wait for 5 ns;
      clk <= '0';

      -- Heavy transient allocation every cycle to force multiple mspace_gc passes
      tag := churn_str(dout, 24);
      digest := (digest rol 3) xor unsigned(dout(63 downto 0)) xor
                unsigned(dout(127 downto 64)) xor unsigned(dout(191 downto 128)) xor
                (x"00000000" & dchain(31));

      if (cyc mod 10) = 0 then
        report "CYC " & integer'image(cyc) & " tag=" & tag & " dig=" & to_hstring(digest);
      end if;
    end loop;
    report "FINAL dig=" & to_hstring(digest) & " nlen=" & integer'image(n_out'length);
    wait;
  end process;
end architecture;
