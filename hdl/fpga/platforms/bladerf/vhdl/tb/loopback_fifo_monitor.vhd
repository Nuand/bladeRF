-- Copyright (c) 2026 Nuand LLC
--
-- Permission is hereby granted, free of charge, to any person obtaining a copy
-- of this software and associated documentation files (the "Software"), to deal
-- in the Software without restriction, including without limitation the rights
-- to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
-- copies of the Software, and to permit persons to whom the Software is
-- furnished to do so, subject to the following conditions:
--
-- The above copyright notice and this permission notice shall be included in
-- all copies or substantial portions of the Software.
--
-- THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
-- IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
-- FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
-- AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
-- LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
-- OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
-- THE SOFTWARE.

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.std_logic_textio.all;
use std.textio.all;
library nuand;
use nuand.bladerf_p.all;

entity loopback_fifo_monitor is
    generic (OUTPUT_FILE : string := "loopback_observed.csv");
end entity;

architecture test of loopback_fifo_monitor is
    signal capture_reset : std_logic := '1';
    signal capture_enable : std_logic := '0';
    signal case_id : natural := 0;
    alias write_clock is << signal .bladerf_tb.U_bladerf.U_rx_loopack_fifo.wrclk : std_logic >>;
    alias read_clock is << signal .bladerf_tb.U_bladerf.U_rx_loopack_fifo.rdclk : std_logic >>;
    alias write_request is << signal .bladerf_tb.U_bladerf.U_rx_loopack_fifo.wrreq : std_logic >>;
    alias read_request is << signal .bladerf_tb.U_bladerf.U_rx_loopack_fifo.rdreq : std_logic >>;
    alias write_full is << signal .bladerf_tb.U_bladerf.U_rx_loopack_fifo.wrfull : std_logic >>;
    alias read_empty is << signal .bladerf_tb.U_bladerf.U_rx_loopack_fifo.rdempty : std_logic >>;
    alias write_data is << signal .bladerf_tb.U_bladerf.U_rx_loopack_fifo.data : std_logic_vector(31 downto 0) >>;
    alias read_data is << signal .bladerf_tb.U_bladerf.U_rx_loopack_fifo.q : std_logic_vector(31 downto 0) >>;
    alias mux_i is << signal .bladerf_tb.U_bladerf.rx_mux_i : signed(15 downto 0) >>;
    alias mux_q is << signal .bladerf_tb.U_bladerf.rx_mux_q : signed(15 downto 0) >>;
    alias mux_valid is << signal .bladerf_tb.U_bladerf.rx_mux_valid : std_logic >>;
    file observed_file : text open write_mode is OUTPUT_FILE;
    procedure emit(kind : string; index : natural;
                   value : std_logic_vector(31 downto 0)) is
        variable row : line;
    begin
        write(row, kind & ",");
        write(row, case_id);
        write(row, string'(","));
        write(row, index);
        write(row, string'(","));
        hwrite(row, value);
        write(row, string'(","));
        write(row, now);
        writeline(observed_file, row);
        flush(observed_file);
    end procedure;
begin
    capture_write : process(write_clock)
        variable writes : natural := 0;
    begin
        if rising_edge(write_clock) then
            if capture_reset = '1' then
                writes := 0;
            elsif capture_enable = '1' then
                assert not (write_request = '1' and write_full = '1')
                    report "PREREQUISITE: FIFO overflow" severity failure;
                if write_request = '1' and write_full = '0' then
                    emit("write", writes, write_data);
                    writes := writes + 1;
                end if;
            end if;
        end if;
    end process;
    capture_read : process(read_clock)
        variable reads, received : natural := 0;
    begin
        if rising_edge(read_clock) then
            if capture_reset = '1' then
                reads := 0;
                received := 0;
            elsif capture_enable = '1' then
                assert not (read_request = '1' and read_empty = '1')
                    report "PREREQUISITE: FIFO underflow" severity failure;
                if read_request = '1' and read_empty = '0' then
                    emit("read", reads, read_data);
                    reads := reads + 1;
                end if;
                if mux_valid = '1' then
                    emit("mux", received, std_logic_vector(mux_i & mux_q));
                    received := received + 1;
                end if;
            end if;
        end if;
    end process;
end architecture;
