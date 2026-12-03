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

entity adsb_stream_tb is
end entity;

architecture test of adsb_stream_tb is
    signal c4, pclk, rx : std_logic := '0';
    signal run_rx_clock : boolean := true;
    signal ctl : std_logic_vector(12 downto 0);
    signal gpif : std_logic_vector(31 downto 0);
    signal iq_data : signed(11 downto 0) := (others => '0');
    signal iq_select : std_logic := '0';
    signal cts, dac_cs : std_logic;
    signal passed : boolean := false;
begin
    c4 <= not c4 after 13.021 ns;
    pclk <= not pclk after 5 ns;
    rx <= not rx after 15.625 ns when run_rx_clock else '0';

    dut : entity work.bladerf(adsb_bladerf)
        port map (
            c4_clock => c4, dac_sdo => '0', dac_csx => dac_cs,
            lms_rx_clock_out => rx, lms_rx_data => iq_data,
            lms_rx_iq_select => iq_select, c4_tx_clock => c4, lms_pll_out => c4,
            si_scl => open, si_sda => open, fx3_pclk => pclk, fx3_gpif => gpif,
            fx3_ctl => ctl, fx3_uart_txd => '1', fx3_uart_cts => cts,
            ref_vctcxo_tune => '0', ref_sma_clock => '0', mini_exp1 => open,
            mini_exp2 => open, exp_present => '0', exp_spi_miso => '0',
            exp_clock_in => '0', exp_gpio => open
        );

    process
        alias fifo_clear is << signal dut.U_rx_sample_fifo.aclr : std_logic >>;
        alias meta_clear is << signal dut.U_rx_meta_fifo.aclr : std_logic >>;
        alias gpio is << signal dut.nios_gpo_slv : std_logic_vector(31 downto 0) >>;
        alias source_word is << signal dut.correction_rx_phase_gain : std_logic_vector(31 downto 0) >>;
        alias gain is << signal dut.correction_rx_gain : signed(15 downto 0) >>;
        alias phase is << signal dut.correction_rx_phase : signed(15 downto 0) >>;
        alias msg is << signal dut.fifo_data : std_logic_vector(127 downto 0) >>;
        alias valid is << signal dut.fifo_valid : std_logic >>;
        alias bus_clock is << signal dut.fx3_pclk_pll : std_logic >>;
        alias ss_n is << signal dut.nios_ss_n : std_logic_vector(1 downto 0) >>;
        alias control_clock is << signal dut.\80MHz\ : std_logic >>;
        constant crc_fixture : std_logic_vector(111 downto 0) := x"d001f7a69b7ecff20f584b80758d";
        constant decoded : std_logic_vector(127 downto 0) := crc_fixture & x"0001";
        variable beat, position, i_sample, q_sample : integer;
        variable pulse : boolean;
        variable first_message : natural;
        variable expected : std_logic_vector(31 downto 0);
        variable words : natural;
        variable base : natural;
    begin
        ctl <= (7 => '1', 6 => '1', 4 | 5 | 8 | 10 | 11 | 12 => '0', others => 'Z');
        wait for 2 us;
        assert cts = 'Z' and fifo_clear = '1' severity failure;
        ctl(7) <= '0';
        wait for 1 us;
        assert cts = '1' severity failure;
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

        assert phase = 0 and gain = 4096 severity failure;
        run_rx_clock <= false;
        wait for 100 ns;
        source_word <= force x"01230789";
        wait for 1 us;
        assert phase = 0 and gain = 4096 report "correction changed while sample clock stopped" severity failure;
        run_rx_clock <= true;
        wait for 2 us;
        assert phase = 16#0123# and gain = 16#0789# report "correction did not cross coherently" severity failure;

        for stream in 1 to 2 loop
            if stream = 1 then
                gpio <= force x"00000080";
                words := 1024;
            else
                gpio <= force x"00000000";
                words := 2048;
            end if;
            base := 4096 * stream;
            ctl(4) <= '1';
            wait for 500 ns;
            assert fifo_clear = '0' report "ADS-B FIFO held in reset with RX enabled" severity failure;
            assert meta_clear = '0' severity failure;
            first_message := 0;
            if stream = 1 then
                source_word <= force x"00001000";
                for sample in 0 to 2600 loop
                    beat := sample - 512;
                    pulse := false;
                    if beat >= 0 and beat < 128 then
                        position := beat / 8;
                        pulse := position = 0 or position = 2 or position = 7 or position = 9;
                    elsif beat >= 128 and beat < 1920 then
                        position := (beat - 128) / 16;
                        pulse := (crc_fixture(8*(position/8) + 7 - position mod 8) = '1')
                                 = (beat mod 16 < 8);
                    end if;
                    i_sample := 0;
                    q_sample := 0;
                    if pulse then
                        case sample mod 4 is
                            when 0 => i_sample := 1400;
                            when 1 => q_sample := 1400;
                            when 2 => i_sample := -1400;
                            when others => q_sample := -1400;
                        end case;
                    end if;
                    wait until falling_edge(rx);
                    iq_data <= to_signed(i_sample, 12);
                    iq_select <= '1';
                    wait until falling_edge(rx);
                    iq_data <= to_signed(q_sample, 12);
                    iq_select <= '0';
                end loop;
                first_message := 1;
            end if;
            wait until falling_edge(rx);
            valid <= force '1';
            for i in first_message to words / 4 - 1 loop
                msg <= force std_logic_vector(to_unsigned(base + i*4 + 3, 32)) &
                             std_logic_vector(to_unsigned(base + i*4 + 2, 32)) &
                             std_logic_vector(to_unsigned(base + i*4 + 1, 32)) &
                             std_logic_vector(to_unsigned(base + i*4, 32));
                wait until falling_edge(rx);
            end loop;
            valid <= force '0';
            wait until not is_x(gpif) for 2 us;
            for i in 0 to words - 1 loop
                wait until falling_edge(bus_clock);
                expected := std_logic_vector(to_unsigned(base + i, 32));
                if stream = 1 and i < 4 then
                    expected := decoded(32*i + 31 downto 32*i);
                end if;
                assert gpif = expected
                    report "wrong GPIF word " & integer'image(i) & ": " & to_hstring(gpif)
                    severity failure;
            end loop;
            ctl(4) <= '0';
            wait for 500 ns;
            assert fifo_clear = '1' and meta_clear = '1' report "stale FIFO on RX disable" severity failure;
        end loop;
        ctl(7) <= '1';
        wait for 500 ns;
        assert cts = 'Z' and phase = 0 and gain = 4096 severity failure;
        report "classic ADS-B reference frame, correction, restart and both USB burst sizes passed";
        passed <= true;
        wait;
    end process;
    process
    begin
        wait for 250 us;
        assert passed report "classic ADS-B transfer timed out" severity failure;
        std.env.finish;
    end process;
end architecture;
