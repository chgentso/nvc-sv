set -xe

pwd
which nvc

cat > inline1.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity inline_stage is
  generic (
    W : positive := 8
  );
  port (
    clk   : in  std_logic;
    rst   : in  std_logic;
    en    : in  std_logic := '1';
    v_in  : in  std_logic;
    d_in  : in  std_logic_vector(W - 1 downto 0);
    v_out : out std_logic;
    d_out : out std_logic_vector(W - 1 downto 0);
    dbg   : out std_logic
  );
end entity;

architecture rtl of inline_stage is
  type reg_t is record
    v : std_logic;
    d : std_logic_vector(W - 1 downto 0);
  end record;
  signal r, r_next : reg_t := (v => '0', d => (others => '0'));
begin
  p_comb : process (all)
    variable nxt : reg_t;
  begin
    nxt := r;
    if en = '1' then
      nxt.v := v_in;
      nxt.d := std_logic_vector(unsigned(d_in) + 1);
    end if;
    r_next <= nxt;
  end process;

  p_seq : process (clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        r.v <= '0';
        r.d <= (others => '0');
      else
        r <= r_next;
      end if;
    end if;
  end process;

  v_out <= r.v;
  d_out <= r.d;
  dbg   <= r.v xor r.d(0);
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity inline_nib_xor is
  port (
    a : in  std_logic_vector(3 downto 0);
    b : in  std_logic_vector(3 downto 0);
    y : out std_logic_vector(3 downto 0)
  );
end entity;

architecture rtl of inline_nib_xor is
begin
  y <= a xor b;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity inline_top is
  port (
    clk   : in  std_logic;
    rst   : in  std_logic;
    v_in  : in  std_logic;
    d_in  : in  std_logic_vector(7 downto 0);
    v_out : out std_logic;
    d_out : out std_logic_vector(7 downto 0);
    x_out : out std_logic_vector(3 downto 0)
  );
end entity;

architecture rtl of inline_top is
  component inline_stage is
    generic (W : positive := 8);
    port (
      clk   : in  std_logic;
      rst   : in  std_logic;
      en    : in  std_logic := '1';
      v_in  : in  std_logic;
      d_in  : in  std_logic_vector(W - 1 downto 0);
      v_out : out std_logic;
      d_out : out std_logic_vector(W - 1 downto 0);
      dbg   : out std_logic
    );
  end component;

  type arr8_t is array (0 to 3) of std_logic_vector(7 downto 0);
  signal vld : std_logic_vector(0 to 3) := (others => '0');
  signal dat : arr8_t := (others => (others => '0'));
  signal d3_bus  : std_logic_vector(7 downto 0) := (others => '0');
  signal xor_res : std_logic_vector(3 downto 0);
begin
  vld(0) <= v_in;
  dat(0) <= d_in;

  g_stg : for i in 0 to 2 generate
    u_stg : component inline_stage
      generic map (W => 8)
      port map (
        clk   => clk,
        rst   => rst,
        en    => '1',
        v_in  => vld(i),
        d_in  => dat(i),
        v_out => vld(i + 1),
        d_out => dat(i + 1),
        dbg   => open
      );
  end generate;

  d3_bus <= dat(3);

  u_xor : entity work.inline_nib_xor
    port map (
      a => d3_bus(7 downto 4),
      b => d3_bus(3 downto 0),
      y => xor_res
    );

  v_out <= vld(3);
  d_out <= d3_bus;
  x_out <= xor_res;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity inline1_tb is
end entity;

architecture sim of inline1_tb is
  signal clk   : std_logic := '0';
  signal rst   : std_logic := '1';
  signal v_in  : std_logic := '0';
  signal d_in  : std_logic_vector(7 downto 0) := (others => '0');
  signal v_out : std_logic;
  signal d_out : std_logic_vector(7 downto 0);
  signal x_out : std_logic_vector(3 downto 0);
begin
  dut : entity work.inline_top
    port map (
      clk   => clk,
      rst   => rst,
      v_in  => v_in,
      d_in  => d_in,
      v_out => v_out,
      d_out => d_out,
      x_out => x_out
    );

  p_mon : process (v_out, d_out, x_out)
  begin
    report "MON v=" & std_logic'image(v_out)
         & " d=" & to_hstring(d_out)
         & " x=" & to_hstring(x_out);
  end process;

  p_stim : process
  begin
    for cyc in 0 to 15 loop
      if cyc = 2 then
        rst <= '0';
      end if;
      if cyc >= 3 and cyc <= 10 then
        v_in <= '1';
        d_in <= std_logic_vector(to_unsigned(cyc * 13, 8));
      else
        v_in <= '0';
      end if;
      wait for 5 ns;
      clk <= '1';
      wait for 5 ns;
      clk <= '0';
    end loop;
    report "done";
    wait;
  end process;
end architecture;
EOF

nvc --std=2008 --work=w_off -a inline1.vhd
nvc --std=2008 --work=w_off --rtl-islands=off -e inline1_tb
nvc --std=2008 --work=w_off -r --format=fst --wave=off.fst inline1_tb > off.log 2>&1

nvc --std=2008 --work=w_hier -a inline1.vhd
NVC_DUMP_ISLANDS=1 nvc --std=2008 --work=w_hier --rtl-islands=hier -e inline1_tb > dump.log 2>&1
cat dump.log

# All 3 pipeline stages + comb leaf must be inlined into DUT (single island)
grep -q 'W_HIER.INLINE1_TB.DUT islands=1 fused_procs=22/22' dump.log
if grep -q 'U_STG.INLINE_STAGE islands=' dump.log; then
  echo "FAIL: child stage was not inlined into parent" >&2
  exit 1
fi
if grep -q 'U_XOR islands=' dump.log; then
  echo "FAIL: comb leaf child was not inlined into parent" >&2
  exit 1
fi

nvc --std=2008 --work=w_hier -r --format=fst --wave=hier.fst inline1_tb > hier.log 2>&1
nvc --std=2008 --work=w_hier -r --no-island-fast inline1_tb > nofast.log 2>&1
NVC_ISLAND_SPEC_STRESS=2 NVC_ISLAND_SPEC_START=0 \
  nvc --std=2008 --work=w_hier -r inline1_tb > stress.log 2>&1

sed -i '/JIT code footprint/d' off.log hier.log nofast.log stress.log
grep -q "done" off.log
diff -u off.log hier.log
diff -u off.log nofast.log
diff -u off.log stress.log

if command -v fst2vcd >/dev/null 2>&1; then
  fst2vcd off.fst | sed '/^\$date/,/^\$end/d' > off.vcd
  fst2vcd hier.fst | sed '/^\$date/,/^\$end/d' > hier.vcd
  diff -u off.vcd hier.vcd
fi
