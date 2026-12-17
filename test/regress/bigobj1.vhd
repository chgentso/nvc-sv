-- Objects larger than the maximum supported object size are reported
-- before any storage is allocated

package bigobj1_pack is
    type mem_t is array (natural range <>) of bit_vector(31 downto 0);
    type imem_t is array (natural range <>) of integer;

    type rec_t is record
        a, b : imem_t(0 to 2**27 + 2**26);
    end record;

    type ram_pt is protected
        procedure put (a : natural; d : bit_vector);
    end protected;

    type mem_ptr is access mem_t;
end package;

package body bigobj1_pack is
    type ram_pt is protected body
        variable mem : mem_t(0 to 2**27 - 1);   -- 4 GiB

        procedure put (a : natural; d : bit_vector) is
        begin
            mem(a) := d;
        end procedure;
    end protected body;
end package body;

-------------------------------------------------------------------------------

use work.bigobj1_pack.all;

entity bigobj1_var is
end entity;

architecture test of bigobj1_var is
begin
    process is
        variable mem : mem_t(0 to 2**27 - 1);   -- 4 GiB
    begin
        mem(5) := x"12345678";
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

use work.bigobj1_pack.all;

entity bigobj1_int is
end entity;

architecture test of bigobj1_int is
begin
    process is
        variable mem : imem_t(0 to 2**28 - 1);  -- 2 GiB with 64-bit integer
    begin
        mem(5) := 42;
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

use work.bigobj1_pack.all;

entity bigobj1_pt is
end entity;

architecture test of bigobj1_pt is
    shared variable ram : ram_pt;
begin
    process is
    begin
        ram.put(5, x"12345678");
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

use work.bigobj1_pack.all;

entity bigobj1_proc is
end entity;

architecture test of bigobj1_proc is
    procedure work_on (a : natural) is
        variable mem : mem_t(0 to 2**27 - 1);
    begin
        mem(a) := x"12345678";
    end procedure;
begin
    process is
    begin
        work_on(5);
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

use work.bigobj1_pack.all;

entity bigobj1_const is
end entity;

architecture test of bigobj1_const is
    constant c : mem_t(0 to 2**27 - 1) := (others => x"00000001");
begin
    process is
    begin
        report to_hstring(c(5));
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

use work.bigobj1_pack.all;

entity bigobj1_rec is
end entity;

architecture test of bigobj1_rec is
begin
    process is
        variable r : rec_t;                     -- 3 GiB
    begin
        r.a(1) := 5;
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

use work.bigobj1_pack.all;

entity bigobj1_sig is
end entity;

architecture test of bigobj1_sig is
    signal mem : mem_t(0 to 2**27 - 1);
begin
    mem(5) <= x"12345678";
end architecture;

-------------------------------------------------------------------------------

use work.bigobj1_pack.all;

entity bigobj1_new is
end entity;

architecture test of bigobj1_new is
begin
    process is
        variable p : mem_ptr;
    begin
        p := new mem_t(0 to 2**27 - 1);
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

use work.bigobj1_pack.all;

entity bigobj1_heap is
end entity;

architecture test of bigobj1_heap is
begin
    process is
        variable mem : mem_t(0 to 2**25 - 1);   -- 1 GiB: needs a larger heap
    begin
        mem(5) := x"12345678";
        wait;
    end process;
end architecture;
