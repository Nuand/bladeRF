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
use work.fifo_readwrite_p.all;
use work.fx3_gpif_p.all;

entity adsb_rx_fifo_tb is
end entity;

architecture sim of adsb_rx_fifo_tb is
    constant message : std_logic_vector(127 downto 0) := x"0123456789abcdeffedcba9876543210";
    signal frame : std_logic_vector(message'range) := message;
    signal rx_clock, read_clock, valid, read_req, passed : std_logic := '0';
    signal reset : std_logic := '1';
    signal empty : std_logic;
    signal data : std_logic_vector(31 downto 0);
begin
    rx_clock <= not rx_clock after 10 ns;
    read_clock <= not read_clock after 5 ns;

    dut : entity work.rx
        port map (
            rx_reset => reset, rx_clock => rx_clock, rx_enable => '1',
            usb_speed => '0', rx_mux_sel => "000", rx_timestamp => (others => '0'),
            trigger_arm => '0', trigger_fire => '0', trigger_master => '0',
            trigger_line => open, packet_en => '0', packet_control => PACKET_CONTROL_DEFAULT,
            mini_exp => "00", meta_fifo_rclock => read_clock, meta_fifo_raclr => reset,
            meta_fifo_rreq => '0', loopback_fifo_wreset => reset,
            loopback_fifo_wclock => rx_clock, loopback_fifo_wdata => (others => '0'),
            loopback_fifo_wreq => '0', sample_fifo_raclr => reset,
            sample_fifo_rclock => read_clock, sample_fifo_rreq => read_req,
            sample_fifo_rdata => data, sample_fifo_rempty => empty,
            adsb_data => frame, adsb_valid => valid
        );

    stimulus : process
    begin
        wait for 100 ns;
        reset <= '0';
        wait for 200 ns;
        wait until falling_edge(rx_clock);
        valid <= '1';
        wait until falling_edge(rx_clock);
        valid <= '0';

        wait until falling_edge(read_clock) and empty = '0';
        read_req <= '1';
        for word in 0 to 3 loop
            wait until rising_edge(read_clock);
            assert empty = '0' and data = message(32*word+31 downto 32*word)
                report "Unexpected ADS-B FIFO word " & integer'image(word) severity failure;
        end loop;
        read_req <= '0';
        wait until falling_edge(read_clock);
        assert empty = '1' report "Extra ADS-B FIFO data" severity failure;

        -- GPIF waits for a complete USB buffer before starting its read.
        wait until falling_edge(rx_clock);
        valid <= '1';
        for slot in 1 to GPIF_BUF_SIZE_SS / 4 loop
            wait until falling_edge(rx_clock);
        end loop;
        frame <= not message;
        wait until falling_edge(rx_clock);
        valid <= '0';

        wait until falling_edge(read_clock);
        read_req <= '1';
        for word in 0 to GPIF_BUF_SIZE_SS - 1 loop
            wait until rising_edge(read_clock);
            assert empty = '0' and data = message(32*(word mod 4)+31 downto 32*(word mod 4))
                report "Unexpected ADS-B block word " & integer'image(word) severity failure;
        end loop;
        for word in 0 to 3 loop
            wait until rising_edge(read_clock);
            assert empty = '0' and data = frame(32*word+31 downto 32*word)
                report "Lost ADS-B frame at the GPIF block boundary" severity failure;
        end loop;
        read_req <= '0';
        wait until falling_edge(read_clock);
        assert empty = '1' report "Extra ADS-B frame" severity failure;
        passed <= '1';
        wait;
    end process;
end architecture;
