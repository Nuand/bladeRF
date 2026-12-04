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
use work.constellation_mapper_p.all;

entity atsc_controls_tb is
end entity;

architecture test of atsc_controls_tb is
    signal passed : boolean := false;
    signal c4, pclk, rx : std_logic := '0';
    signal run_rx_clock : boolean := true;
    signal ctl : std_logic_vector(12 downto 0);
    signal gpif : std_logic_vector(31 downto 0);
    signal cts, dac_cs : std_logic;
begin
    c4 <= not c4 after 13.021 ns;
    pclk <= not pclk after 5 ns;
    rx <= not rx after 15.625 ns when run_rx_clock else '0';

    dut : entity work.bladerf(atsc_tx)
        port map (
            c4_clock => c4, dac_sdo => '0', dac_csx => dac_cs,
            lms_rx_clock_out => rx, lms_rx_data => (others => '0'),
            lms_rx_iq_select => '0', c4_tx_clock => rx, lms_pll_out => c4,
            si_scl => open, si_sda => open, fx3_pclk => pclk, fx3_gpif => gpif,
            fx3_ctl => ctl, fx3_uart_txd => '1', fx3_uart_cts => cts,
            ref_vctcxo_tune => '0', ref_sma_clock => '0', mini_exp1 => open,
            mini_exp2 => open, exp_present => '0', exp_spi_miso => '0',
            exp_clock_in => '0', exp_gpio => open
        );

    process
        type levels_t is array (0 to 7) of integer;
        constant vsb_levels : levels_t := (-4096, -2926, -1755, -585, 585, 1755, 2926, 4096);
        alias mapper_in is << signal dut.U_atsc_transmitter.map_inputs : constellation_mapper_inputs_t >>;
        alias mapper_out is << signal dut.U_atsc_transmitter.map_outputs : constellation_mapper_outputs_t >>;
        alias fifo_clear is << signal dut.U_rx_sample_fifo.aclr : std_logic >>;
        alias meta_clear is << signal dut.U_rx_meta_fifo.aclr : std_logic >>;
        alias gpio is << signal dut.nios_gpo_slv : std_logic_vector(31 downto 0) >>;
        alias ss_n is << signal dut.nios_ss_n : std_logic_vector(1 downto 0) >>;
        alias control_clock is << signal dut.\80MHz\ : std_logic >>;
        alias rx_word is << signal dut.correction_rx_phase_gain : std_logic_vector(31 downto 0) >>;
        alias tx_word is << signal dut.correction_tx_phase_gain : std_logic_vector(31 downto 0) >>;
        alias rx_gain is << signal dut.correction_rx_gain : signed(15 downto 0) >>;
        alias rx_phase is << signal dut.correction_rx_phase : signed(15 downto 0) >>;
        alias tx_gain is << signal dut.correction_tx_gain : signed(15 downto 0) >>;
        alias tx_phase is << signal dut.correction_tx_phase : signed(15 downto 0) >>;
    begin
        ctl <= (7 => '1', 6 => '1', 4 | 5 | 8 | 10 | 11 | 12 => '0', others => 'Z');
        rx_word <= force x"00001000";
        tx_word <= force x"00001000";
        wait for 2 us;
        ctl(7) <= '0';
        wait for 2 us;
        assert cts = '1' severity failure;
        for symbol in vsb_levels'range loop
            mapper_in <= force (std_logic_vector(to_unsigned(symbol, 16)), VSB_8, '1');
            wait until falling_edge(rx);
            wait until falling_edge(rx);
            assert mapper_out.valid = '1' and mapper_out.symbol.re = vsb_levels(symbol)
                and mapper_out.symbol.im = 0 report "incorrect VSB-8 point" severity failure;
        end loop;
        mapper_in <= release;
        for mode in 0 to 3 loop
            gpio <= force std_logic_vector(to_unsigned(mode, 2)) & (29 downto 0 => '0');
            for chip in 0 to 3 loop
                ss_n <= force "11";
                wait until falling_edge(control_clock);
                ss_n <= force std_logic_vector(to_unsigned(chip, 2));
                wait for 1 ns;
                assert dac_cs = '1' report "DAC select changed between control clock edges" severity failure;
                wait until falling_edge(control_clock);
                if chip = 2 or (chip = 0 and mode /= 2) then
                    assert dac_cs = '0' report "DAC select missing" severity failure;
                else
                    assert dac_cs = '1' report "unintended DAC select" severity failure;
                end if;
            end loop;
        end loop;

        assert fifo_clear = '1' and meta_clear = '1' report "disabled RX FIFO retained data" severity failure;
        ctl(4) <= '1';
        wait for 500 ns;
        assert fifo_clear = '0' and meta_clear = '0' report "enabled RX FIFO held clear" severity failure;
        run_rx_clock <= false;
        wait for 100 ns;
        rx_word <= force x"01230abc";
        tx_word <= force x"fedc0789";
        wait for 500 ns;
        assert rx_phase & rx_gain = x"00001000" and tx_phase & tx_gain = x"00001000"
            report "correction changed with stopped sample clocks" severity failure;
        run_rx_clock <= true;
        wait for 2 us;
        assert rx_phase & rx_gain = x"01230abc" and tx_phase & tx_gain = x"fedc0789"
            report "sample domain missed a correction update" severity failure;
        ctl(7) <= '1';
        wait for 500 ns;
        assert rx_phase & rx_gain = x"00001000" and tx_phase & tx_gain = x"00001000"
            report "reset did not restore unity gain" severity failure;
        report "ATSC controls and VSB-8 checks passed";
        passed <= true;
        wait;
    end process;
end architecture;
