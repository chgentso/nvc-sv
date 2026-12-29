-- Copyright (C) 2026  Christos Gentsos
--
-- Self-checking test for native pointer SSA tracking (LLVM SROA) and
-- behavioral O2 tier-up: local unconstrained array descriptors (string and
-- std_logic_vector), records, ascending/descending slices, tight byte/char
-- loops, case statements with duplicate branch targets, and mixed pointer /
-- integer control flow exercised across >1100 calls.

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity jit_sroa1 is
end entity;

architecture test of jit_sroa1 is
    type byte_arr_t is array (natural range <>) of natural range 0 to 255;

    type pkt_t is record
        tag  : natural;
        data : std_logic_vector(15 downto 0);
        text : string(1 to 8);
    end record;

    type str_ptr_t is access string;

    -- Local uarray descriptors, to & downto slices, tight char/bit loops,
    -- and case statement with duplicate targets sharing a basic block.
    function mix_slices(s_asc  : string;
                        s_desc : string;
                        v_desc : std_logic_vector;
                        mode   : natural) return natural is
        variable acc   : natural := 0;
        variable c     : character;
        variable local : string(1 to 4);
        variable sl    : std_logic_vector(7 downto 0);
        variable pick  : natural := 0;
    begin
        -- Duplicate case targets exercise multi-edge PHI deduplication
        case mode mod 8 is
            when 0 | 2 | 4 =>
                local := s_asc(s_asc'left to s_asc'left + 3);
                sl    := v_desc(v_desc'left downto v_desc'left - 7);
                pick  := 1;
            when 1 | 3 =>
                local := s_desc(s_desc'left downto s_desc'left - 3);
                sl    := v_desc(v_desc'right + 7 downto v_desc'right);
                pick  := 2;
            when 5 | 6 | 7 =>
                local := s_asc(s_asc'right - 3 to s_asc'right);
                sl    := v_desc(v_desc'left - 4 downto v_desc'left - 11);
                pick  := 3;
            when others =>
                local := "0000";
                sl    := (others => '0');
                pick  := 0;
        end case;

        -- Tight character loop over local slice descriptor
        for i in local'range loop
            c := local(i);
            acc := (acc * 31 + character'pos(c) + i * pick) mod 65521;
        end loop;

        -- Tight bit loop over descending std_logic_vector slice
        for b in sl'range loop
            if sl(b) = '1' then
                acc := (acc + (b + 1) * 17) mod 65521;
            else
                acc := (acc + 3) mod 65521;
            end if;
        end loop;

        return acc;
    end function;

    -- Mixed pointer/integer control flow: record + local byte array + optional
    -- access pointer tested for null vs non-null across branches.
    procedure eval_pkt(p : pkt_t; variable opt : in str_ptr_t;
                       sel : natural; variable res : out natural) is
        variable buf : byte_arr_t(0 to 7);
        variable sum : natural := p.tag;
        variable k   : natural;
    begin
        for i in 0 to 7 loop
            buf(i) := (character'pos(p.text(i + 1)) + i * 5) mod 256;
        end loop;

        if opt /= null and (sel mod 2 = 0) then
            for i in opt.all'range loop
                sum := (sum * 13 + character'pos(opt.all(i))) mod 65521;
            end loop;
        else
            for i in 0 to 7 loop
                sum := (sum + buf(i) * (i + 1)) mod 65521;
            end loop;
        end if;

        k := to_integer(unsigned(p.data(11 downto 4)));
        case sel mod 4 is
            when 0 | 2 =>
                sum := (sum + k + buf(sel mod 8)) mod 65521;
            when 1 | 3 =>
                sum := (sum + k * 3 + buf(7 - (sel mod 8))) mod 65521;
            when others =>
                null;
        end case;

        res := sum;
    end procedure;

    -- Reference scalar computation (no slices/access pointers) to cross-check
    -- that cold O0 and tiered-up O2 iterations produce identical results.
    function ref_mix_slices(s_asc  : string;
                            s_desc : string;
                            v_desc : std_logic_vector;
                            mode   : natural) return natural is
        variable acc  : natural := 0;
        variable pick : natural;
        variable ch   : character;
        variable bitv : std_logic;
    begin
        case mode mod 8 is
            when 0 | 2 | 4 => pick := 1;
            when 1 | 3     => pick := 2;
            when others    => pick := 3;
        end case;

        for i in 1 to 4 loop
            if pick = 1 then
                ch := s_asc(s_asc'left + i - 1);
            elsif pick = 2 then
                ch := s_desc(s_desc'left - (i - 1));
            else
                ch := s_asc(s_asc'right - 4 + i);
            end if;
            acc := (acc * 31 + character'pos(ch) + i * pick) mod 65521;
        end loop;

        for b in 7 downto 0 loop
            if pick = 1 then
                bitv := v_desc(v_desc'left - (7 - b));
            elsif pick = 2 then
                bitv := v_desc(v_desc'right + b);
            else
                bitv := v_desc(v_desc'left - 4 - (7 - b));
            end if;
            if bitv = '1' then
                acc := (acc + (b + 1) * 17) mod 65521;
            else
                acc := (acc + 3) mod 65521;
            end if;
        end loop;

        return acc;
    end function;

begin
    process
        constant s_asc  : string(3 to 10) := "AbCdEfGh";
        constant s_desc : string(12 downto 5) := "ZyXwVuTs";
        variable v_desc : std_logic_vector(15 downto 0);
        variable pkt    : pkt_t;
        variable opt_s  : str_ptr_t;
        variable null_s : str_ptr_t := null;
        variable got    : natural;
        variable exp    : natural;
        variable p0     : natural;
        variable p1     : natural;
        variable total  : natural := 0;
    begin
        opt_s := new string'("NVC!");
        pkt.text := "HiThere!";

        -- Compute baseline expectations for pkt on first iterations (cold O0)
        pkt.tag  := 0;
        pkt.data := std_logic_vector(to_unsigned(16#A5C3#, 16));
        eval_pkt(pkt, opt_s, 0, p0);
        eval_pkt(pkt, null_s, 1, p1);

        -- Run 1500 iterations (>1024 default behavioral O2 tier-up threshold)
        for iter in 0 to 1499 loop
            v_desc := std_logic_vector(to_unsigned((iter * 257 + 16#5A3C#) mod 65536, 16));
            got := mix_slices(s_asc, s_desc, v_desc, iter);
            exp := ref_mix_slices(s_asc, s_desc, v_desc, iter);
            assert got = exp
                report "mix_slices mismatch at iter " & integer'image(iter)
                       & ": got=" & integer'image(got)
                       & " exp=" & integer'image(exp)
                severity failure;

            -- Verify periodic exact repeat across cold O0 and tiered-up O2
            if iter mod 2 = 0 then
                pkt.tag  := 0;
                pkt.data := std_logic_vector(to_unsigned(16#A5C3#, 16));
                eval_pkt(pkt, opt_s, 0, got);
                assert got = p0
                    report "eval_pkt(opt) mismatch at iter " & integer'image(iter)
                           & ": got=" & integer'image(got)
                           & " exp=" & integer'image(p0)
                    severity failure;
            else
                pkt.tag  := 0;
                pkt.data := std_logic_vector(to_unsigned(16#A5C3#, 16));
                eval_pkt(pkt, null_s, 1, got);
                assert got = p1
                    report "eval_pkt(null) mismatch at iter " & integer'image(iter)
                           & ": got=" & integer'image(got)
                           & " exp=" & integer'image(p1)
                    severity failure;
            end if;

            -- Also vary pkt inputs to prevent trivial constant folding
            pkt.tag  := iter mod 97;
            pkt.data := v_desc;
            eval_pkt(pkt, opt_s, iter, got);
            total := (total + exp + got) mod 65521;
        end loop;

        assert total > 0 report "unexpected zero total" severity failure;
        deallocate(opt_s);
        report "PASS total=" & integer'image(total);
        wait;
    end process;
end architecture;
