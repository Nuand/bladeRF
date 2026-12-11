-- Copyright (c) 2013-2026 Nuand LLC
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

package micro_adsb_fixture is
    signal adc_i, adc_q : std_logic_vector(15 downto 0) := (others => '0');
    signal adc_valid : std_logic := '0';
end package;

use work.micro_adsb_fixture.all;

architecture known_frame of nios_system is
begin
    gpio_out_port <= x"00000080";
    ad9361_data_clock_clk <= ad9361_device_if_rx_clk_in_p;
    ad9361_adc_i0_data <= adc_i;
    ad9361_adc_q0_data <= adc_q;
    ad9361_adc_i0_valid <= adc_valid;
    ad9361_adc_q0_valid <= adc_valid;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use std.textio.all;
use work.micro_adsb_fixture.all;

entity micro_adsb_tb is
end entity;

architecture test of micro_adsb_tb is
    constant fixture : std_logic_vector(111 downto 0) := x"d001f7a69b7ecff20f584b80758d";
    constant decoded : std_logic_vector(127 downto 0) := fixture & x"0001";
    signal c5_clock2, adi_rx_clock : std_logic := '1';
    signal gpif_clock : std_logic := '0';
    signal gpif_data : std_logic_vector(31 downto 0) := (others => 'Z');
    signal gpif_ctl : std_logic_vector(12 downto 0) := (others => 'Z');
    signal messages : natural := 0;
    signal passed : boolean := false;
begin
    c5_clock2 <= not c5_clock2 after 1 sec / 76800000;
    adi_rx_clock <= not adi_rx_clock after 15.625 ns;
    gpif_clock <= not gpif_clock after 5 ns;

    U_bladerf : entity work.bladerf(adsb_bladerf)
        port map (
            c5_clock2      => c5_clock2,
            pwr_status     => '0',
            adi_rx_clock   => adi_rx_clock,
            adi_rx_data    => (others => '0'),
            adi_rx_frame   => '0',
            adi_ctrl_out   => (others => '0'),
            adf_muxout     => '0',
            fx3_pclk       => gpif_clock,
            fx3_gpif       => gpif_data,
            fx3_ctl        => gpif_ctl,
            fx3_uart_txd   => '1',
            exp_present    => '0',
            exp_clock_req  => '0',
            hw_rev         => (others => '0')
        );

    observe : process
        alias msg is << signal U_bladerf.fifo_data : std_logic_vector(127 downto 0) >>;
        alias valid is << signal U_bladerf.fifo_valid : std_logic >>;
    begin
        wait until rising_edge(adi_rx_clock);
        if valid = '1' and msg(0) = '1' then
            assert msg = decoded report "wrong aggregator payload " & to_hstring(msg) severity failure;
            messages <= messages + 1;
            report "MICRO_ADSB_AGG " & to_hstring(msg);
        end if;
    end process;

    stimulus : process
        alias reset_rx is << signal U_bladerf.rx_reset : std_logic >>;
        alias enable is << signal U_bladerf.rx_enable_pclk : std_logic >>;
        alias bus_clock is << signal U_bladerf.fx3_pclk_pll : std_logic >>;
        variable pulse : boolean;
        variable beat, position, i_sample, q_sample : integer;
        variable expected : std_logic_vector(31 downto 0);
        file capture : text open write_mode is "gpif.hex";
        variable word : line;
    begin
        gpif_ctl <= (7 | 6 => '1', 4 | 5 | 8 | 10 | 11 | 12 => '0', others => 'Z');
        wait for 1150 us;
        gpif_ctl(7) <= '0';
        wait for 1 us;
        gpif_ctl(4) <= '1';
        wait for 1 us;
        assert reset_rx = '0' and enable = '1' report "Micro RX was not ready" severity failure;
        for sample in 0 to 2600 loop
            beat := sample - 512;
            pulse := false;
            if beat >= 0 and beat < 128 then
                position := beat / 8;
                pulse := position = 0 or position = 2 or position = 7 or position = 9;
            elsif beat >= 128 and beat < 1920 then
                position := (beat - 128) / 16;
                pulse := (fixture(8*(position/8) + 7 - position mod 8) = '1')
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
            wait until falling_edge(adi_rx_clock);
            adc_i <= std_logic_vector(to_signed(i_sample, 16));
            adc_q <= std_logic_vector(to_signed(q_sample, 16));
            adc_valid <= '1';
            wait until falling_edge(adi_rx_clock);
            adc_valid <= '0';
        end loop;
        wait for 10 us;
        assert messages = 1 report "did not receive one known frame" severity failure;
        wait until not is_x(gpif_data) for 700 us;
        for i in 0 to 1023 loop
            wait until falling_edge(bus_clock);
            expected := (others => '0');
            if i < 4 then
                expected := decoded(32*i + 31 downto 32*i);
            end if;
            assert gpif_data = expected
                report "GPIF word " & integer'image(i) & " expected " & to_hstring(expected) &
                       " got " & to_hstring(gpif_data) severity failure;
            hwrite(word, gpif_data);
            writeline(capture, word);
        end loop;
        report "MICRO_ADSB_GPIF 1024 words exact";
        passed <= true;
        wait;
    end process;
end architecture;
