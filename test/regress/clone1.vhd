package clone1_pkg is
    procedure clear (signal s : out bit);
end package;

package body clone1_pkg is
    procedure clear (signal s : out bit) is
    begin
        s <= '0';
    end procedure;
end package body;

-------------------------------------------------------------------------------

use work.clone1_pkg.all;

entity clone1_cell is
end entity;

architecture rtl of clone1_cell is
begin
    b : block
        signal r1 : bit := '1';
        signal r2 : bit := '1';
    begin
        process is
            procedure reset is
            begin
                r1 <= '0';
            end procedure;
        begin
            reset;
            clear(r2);
            wait for 1 ns;
            assert r1 = '0' and r2 = '0';
            report r1'path_name;
            wait;
        end process;
    end block;

    g : for k in 1 to 2 generate
        signal t : bit;
    begin
        t <= '1';
    end generate;
end architecture;

-------------------------------------------------------------------------------

-- Uses 'INSTANCE_NAME, elaborated between two clones of the cell
entity clone1_name is
end entity;

architecture rtl of clone1_name is
begin
    process is
    begin
        report clone1_name'instance_name;
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

entity clone1 is
end entity;

architecture test of clone1 is
    component clone1_cell is
    end component;
begin
    -- Cloned blocks must keep the layout of the first block whose
    -- processes and subprograms they reuse when 'INSTANCE_NAME or a
    -- generate statement is elaborated in between
    c0 : component clone1_cell;
    u0 : entity work.clone1_cell;
    u1 : entity work.clone1_cell;
    n0 : entity work.clone1_name;
    u2 : entity work.clone1_cell;
    c1 : component clone1_cell;

    g : for i in 1 to 2 generate
        c : entity work.clone1_cell;
    end generate;
end architecture;
