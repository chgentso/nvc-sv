# Copyright (C) 2026  Christos Gentsos
set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SV_ENGINE NVC_SV_CORE_DUMP NVC_SIM_THREADS NVC_THREADS

# Regression test: under --vhdl-engine=auto, only VHDL subtrees that fuse an
# eligible Verilog child (CORE_REG_MIXED_FUSED) should lower into VHDL svcore.
# A pure-VHDL stateful block (>=256 FFs, >=64 processes) sitting alongside a
# sibling behavioral Verilog module in the same testbench must NOT be promoted
# into VHDL svcore under --vhdl-engine=auto, while both Direction A (SV parent
# fusing VHDL child) and Direction B (VHDL parent fusing SV child) continue to
# fuse under --vhdl-engine=auto and --vhdl-engine=core remains untouched.

cat >am_sv.sv <<'EOF_SV'
// Non-fusable behavioral Verilog sibling (delay control prevents svcore fusion)
module am_behav_sv (
  input  logic       clk,
  input  logic [7:0] din,
  output logic [7:0] dout
);
  initial dout = 8'h00;
  always @(posedge clk) begin
    #1 dout <= din ^ 8'ha5;
  end
endmodule

// Fusable SV leaf for Direction B (VHDL parent -> SV child)
module am_sv_leaf (
  input  logic       clk,
  input  logic       rst,
  input  logic [7:0] din,
  output logic [7:0] dout
);
  always_ff @(posedge clk) begin
    if (rst)
      dout <= 8'h00;
    else
      dout <= din + 8'd3;
  end
endmodule

// Direction A: SV parent -> VHDL child
module am_sv_parent (
  input  logic       clk,
  input  logic       rst,
  input  logic [7:0] din,
  output logic [7:0] dout
);
  logic [7:0] vq;
  am_vhdl_leaf u_vleaf (
    .clk  (clk),
    .rst  (rst),
    .din  (din),
    .dout (vq)
  );
  always_ff @(posedge clk) begin
    if (rst)
      dout <= 8'h00;
    else
      dout <= vq ^ 8'h5a;
  end
endmodule
EOF_SV

cat >am_vhdl.vhd <<'EOF_VHD'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- Pure-VHDL stateful block with 64 clocked processes and 320 FFs (>=256 FFs
-- and >=64 procs, low I/O ratio so old pure-VHDL auto heuristic would promote).
entity am_pure_big is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of am_pure_big is
  type lane_arr_t is array (0 to 63) of std_logic_vector(7 downto 0);
  signal r0, r1, r2, r3, r4 : lane_arr_t := (others => (others => '0'));
begin
  g_lanes : for i in 0 to 63 generate
    p_lane : process (clk)
      variable seed : unsigned(7 downto 0);
    begin
      if rising_edge(clk) then
        if rst = '1' then
          r0(i) <= (others => '0');
          r1(i) <= (others => '0');
          r2(i) <= (others => '0');
          r3(i) <= (others => '0');
          r4(i) <= (others => '0');
        else
          if i = 0 then
            seed := unsigned(din);
          else
            seed := unsigned(r4(i - 1));
          end if;
          r0(i) <= std_logic_vector(seed + to_unsigned(i mod 13, 8));
          r1(i) <= r0(i) xor x"11";
          r2(i) <= r1(i) xor x"22";
          r3(i) <= r2(i) xor x"44";
          r4(i) <= std_logic_vector(unsigned(r3(i)) + 1);
        end if;
      end if;
    end process;
  end generate;

  dout <= r4(63);
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity am_vhdl_leaf is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of am_vhdl_leaf is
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

-- Direction B: VHDL parent -> fusable SV child
entity am_vhdl_parent is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of am_vhdl_parent is
  component am_sv_leaf is
    port (
      clk  : in  std_logic;
      rst  : in  std_logic;
      din  : in  std_logic_vector(7 downto 0);
      dout : out std_logic_vector(7 downto 0)
    );
  end component;
  signal sv_q : std_logic_vector(7 downto 0) := (others => '0');
begin
  u_svl : am_sv_leaf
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

-- Case 1: VHDL TB with large pure-VHDL DUT + sibling behavioral Verilog module
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity tb_am_pure_sibling is
end entity;

architecture sim of tb_am_pure_sibling is
  component am_behav_sv is
    port (
      clk  : in  std_logic;
      din  : in  std_logic_vector(7 downto 0);
      dout : out std_logic_vector(7 downto 0)
    );
  end component;

  signal clk     : std_logic := '0';
  signal rst     : std_logic := '1';
  signal din     : std_logic_vector(7 downto 0) := (others => '0');
  signal q_pure  : std_logic_vector(7 downto 0);
  signal q_behav : std_logic_vector(7 downto 0);
begin
  u_pure : entity work.am_pure_big
    port map (clk => clk, rst => rst, din => din, dout => q_pure);

  u_behav : am_behav_sv
    port map (clk => clk, din => din, dout => q_behav);

  process
    variable acc : unsigned(15 downto 0) := (others => '0');
  begin
    for cyc in 0 to 40 loop
      if cyc < 3 then
        rst <= '1';
      else
        rst <= '0';
      end if;
      din <= std_logic_vector(to_unsigned((cyc * 7 + 1) mod 256, 8));
      clk <= '0'; wait for 5 ns;
      clk <= '1'; wait for 5 ns;
      if cyc >= 3 then
        acc := acc + resize(unsigned(q_pure), 16) + resize(unsigned(q_behav), 16);
      end if;
    end loop;
    report "PURE_SIBLING=" & integer'image(to_integer(acc));
    wait;
  end process;
end architecture;

-- Case 2: VHDL TB with pure-VHDL DUT + sibling behavioral SV + Direction A + Direction B
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity tb_am_mixed_all is
end entity;

architecture sim of tb_am_mixed_all is
  component am_behav_sv is
    port (
      clk  : in  std_logic;
      din  : in  std_logic_vector(7 downto 0);
      dout : out std_logic_vector(7 downto 0)
    );
  end component;
  component am_sv_parent is
    port (
      clk  : in  std_logic;
      rst  : in  std_logic;
      din  : in  std_logic_vector(7 downto 0);
      dout : out std_logic_vector(7 downto 0)
    );
  end component;

  signal clk     : std_logic := '0';
  signal rst     : std_logic := '1';
  signal din     : std_logic_vector(7 downto 0) := (others => '0');
  signal q_pure  : std_logic_vector(7 downto 0);
  signal q_behav : std_logic_vector(7 downto 0);
  signal q_dira  : std_logic_vector(7 downto 0);
  signal q_dirb  : std_logic_vector(7 downto 0);
begin
  u_pure : entity work.am_pure_big
    port map (clk => clk, rst => rst, din => din, dout => q_pure);

  u_behav : am_behav_sv
    port map (clk => clk, din => din, dout => q_behav);

  u_dira : am_sv_parent
    port map (clk => clk, rst => rst, din => din, dout => q_dira);

  u_dirb : entity work.am_vhdl_parent
    port map (clk => clk, rst => rst, din => din, dout => q_dirb);

  process
    variable acc : unsigned(15 downto 0) := (others => '0');
  begin
    for cyc in 0 to 40 loop
      if cyc < 3 then
        rst <= '1';
      else
        rst <= '0';
      end if;
      din <= std_logic_vector(to_unsigned((cyc * 5 + 3) mod 256, 8));
      clk <= '0'; wait for 5 ns;
      clk <= '1'; wait for 5 ns;
      if cyc >= 3 then
        acc := acc + resize(unsigned(q_pure), 16)
                   + resize(unsigned(q_behav), 16)
                   + resize(unsigned(q_dira), 16)
                   + resize(unsigned(q_dirb), 16);
      end if;
    end loop;
    report "MIXED_ALL=" & integer'image(to_integer(acc));
    wait;
  end process;
end architecture;
EOF_VHD

nvc --std=2008 -a am_vhdl.vhd
nvc --std=2008 -a am_sv.sv

# 1. Case 1: reference vs --vhdl-engine=auto vs --vhdl-engine=core
nvc --std=2008 --sv-engine=islands --vhdl-engine=off -e tb_am_pure_sibling
nvc --std=2008 -r tb_am_pure_sibling 2>&1 | grep 'PURE_SIBLING=' > ref1.txt

NVC_VHDL_CORE_DUMP=1 \
  nvc --std=2008 --sv-engine=auto --vhdl-engine=auto -e tb_am_pure_sibling > auto1_elab.log 2>&1
if grep -q 'VHDL-CORE: lowered' auto1_elab.log; then
  echo "FAIL: pure-VHDL subtree lowered under --vhdl-engine=auto with sibling Verilog"
  cat auto1_elab.log
  exit 1
fi
nvc --std=2008 -r tb_am_pure_sibling 2>&1 | grep 'PURE_SIBLING=' > auto1.txt
diff -u ref1.txt auto1.txt

# Explicit --vhdl-engine=core MUST still lower u_pure
NVC_VHDL_CORE_DUMP=1 \
  nvc --std=2008 --sv-engine=auto --vhdl-engine=core -e tb_am_pure_sibling > core1_elab.log 2>&1
grep -qi 'VHDL-CORE: lowered WORK\.tb_am_pure_sibling\.u_pure.*promotable=1' core1_elab.log
nvc --std=2008 -r tb_am_pure_sibling 2>&1 | grep 'PURE_SIBLING=' > core1.txt
diff -u ref1.txt core1.txt

# 2. Case 2: pure-VHDL stays off svcore under auto while Direction A and B fuse
nvc --std=2008 --sv-engine=islands --vhdl-engine=off -e tb_am_mixed_all
nvc --std=2008 -r tb_am_mixed_all 2>&1 | grep 'MIXED_ALL=' > ref2.txt

NVC_SV_CORE_DUMP=1 NVC_VHDL_CORE_DUMP=1 \
  nvc --std=2008 --sv-engine=auto --vhdl-engine=auto -e tb_am_mixed_all > auto2_elab.log 2>&1
if grep -qi 'u_pure.*mixed_fused\|VHDL-CORE: lowered.*u_pure\|region\[.*\].*u_pure' auto2_elab.log; then
  echo "FAIL: pure-VHDL u_pure lowered under --vhdl-engine=auto"
  cat auto2_elab.log
  exit 1
fi
grep -q 'SVCORE: 2 regions ' auto2_elab.log
grep -qi 'region\[.*\] WORK\.tb_am_mixed_all\.u_dira.*mixed_fused=1' auto2_elab.log
grep -qi 'region\[.*\] WORK\.tb_am_mixed_all\.u_dirb:.*mixed_fused=1' auto2_elab.log
nvc --std=2008 -r tb_am_mixed_all 2>&1 | grep 'MIXED_ALL=' > auto2.txt
diff -u ref2.txt auto2.txt
