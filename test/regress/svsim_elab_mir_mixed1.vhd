library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package svsim_elab_mir_mixed1_pkg is
   type t_out_rec is record
      tag   : std_logic_vector(7 downto 0);
      sum   : std_logic_vector(7 downto 0);
      valid : std_logic;
   end record;
end package;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.svsim_elab_mir_mixed1_pkg.all;

entity svsim_elab_mir_mixed1_dut is
   port (
      clk   : in  std_logic;
      rst_n : in  std_logic;
      din   : in  std_logic_vector(7 downto 0);
      o     : out t_out_rec
   );
end entity;

architecture rtl of svsim_elab_mir_mixed1_dut is
   component svsim_elab_mir_mixed1_leaf is
      port (
         clk   : in  std_logic;
         rst_n : in  std_logic;
         din   : in  std_logic_vector(7 downto 0);
         q     : out std_logic_vector(7 downto 0);
         v     : out std_logic
      );
   end component;

   signal leaf_q : std_logic_vector(7 downto 0);
   signal leaf_v : std_logic;
begin
   u_leaf : svsim_elab_mir_mixed1_leaf
      port map (
         clk   => clk,
         rst_n => rst_n,
         din   => din,
         q     => leaf_q,
         v     => leaf_v
      );

   o.tag   <= std_logic_vector(unsigned(din) xor x"3c");
   o.sum   <= leaf_q;
   o.valid <= leaf_v;
end architecture;
