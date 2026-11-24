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

library nuand;
    use nuand.fifo_readwrite_p.all;
    use nuand.bladerf_p.all;
    use nuand.fx3_gpif_p.all;

entity fx3_gpif_iq_8bit_round_tb is
    generic (
        ENABLE_CHANNEL_0            : std_logic := '1';
        ENABLE_CHANNEL_1            : std_logic := '1'
    );
end entity;

architecture arch of fx3_gpif_iq_8bit_round_tb is

    type fx3_gpif_t is record
        gpif_in   :  std_logic_vector(31 downto 0);
        gpif_out  :  std_logic_vector(31 downto 0);
        gpif_oe   :  std_logic;
        ctl_in    :  std_logic_vector(12 downto 0);
        ctl_out   :  std_logic_vector(12 downto 0);
        ctl_oe    :  std_logic_vector(12 downto 0);
    end record;

    signal sys_rst       :  std_logic := '1';

    signal fx3_pclk      :  std_logic := '1';
    signal fx3_pclk_pll  :  std_logic := '1';

    signal rx_enable     :  std_logic;
    signal fx3_gpif      :  fx3_gpif_t;
    signal fx3_gpif_i    :  std_logic_vector(31 downto 0);
    signal fx3_ctl_i     :  std_logic_vector(12 downto 0);

    signal rx_clock            :  std_logic   := '1' ;

    signal rx_sample_fifo      :  rx_fifo_t           := RX_FIFO_T_DEFAULT;
    signal tx_sample_fifo      :  tx_fifo_t           := TX_FIFO_T_DEFAULT;
    signal rx_meta_fifo        :  meta_fifo_rx_t      := META_FIFO_RX_T_DEFAULT;
    signal tx_meta_fifo        :  meta_fifo_tx_t      := META_FIFO_TX_T_DEFAULT;

    constant RX_HALF_PERIOD    :  time  := 1.0/(9.0e6)/2.0*1 sec ;

    signal adc_controls        :   sample_controls_t(0 to 1)  := (others => SAMPLE_CONTROL_DISABLE);
    signal adc_streams         :   sample_streams_t(adc_controls'range)        := (others => ZERO_SAMPLE);

    signal trigger_signal_sync_tb      : std_logic;

    signal verified : boolean := false;

begin

    -- ========================================================================
    -- Unit under test
    -- Clock domain: fx3_pclk_pll
    U_fx3_gpif : entity nuand.fx3_gpif
        port map (
            pclk                => fx3_pclk_pll,
            reset               => sys_rst,
            usb_speed           => '0',
            gpif_in             => fx3_gpif.gpif_in,
            gpif_out            => fx3_gpif.gpif_out,
            gpif_oe             => fx3_gpif.gpif_oe,
            ctl_in              => fx3_gpif.ctl_in,
            ctl_out             => fx3_gpif.ctl_out,
            ctl_oe              => fx3_gpif.ctl_oe,
            tx_enable           => open,
            rx_enable           => rx_enable,
            meta_enable         => '0',
            packet_enable       => '0',
            tx_fifo_write       => tx_sample_fifo.wreq,
            tx_fifo_full        => tx_sample_fifo.wfull,
            tx_fifo_empty       => tx_sample_fifo.wempty,
            tx_fifo_usedw       => tx_sample_fifo.wused,
            tx_fifo_data        => tx_sample_fifo.wdata,
            tx_timestamp        => (others => '0'),
            tx_meta_fifo_write  => tx_meta_fifo.wreq,
            tx_meta_fifo_full   => tx_meta_fifo.wfull,
            tx_meta_fifo_empty  => tx_meta_fifo.wempty,
            tx_meta_fifo_usedw  => tx_meta_fifo.wused,
            tx_meta_fifo_data   => tx_meta_fifo.wdata,
            rx_fifo_read        => rx_sample_fifo.rreq,
            rx_fifo_full        => rx_sample_fifo.rfull,
            rx_fifo_empty       => rx_sample_fifo.rempty,
            rx_fifo_usedw       => rx_sample_fifo.rused,
            rx_fifo_data        => rx_sample_fifo.rdata,
            rx_meta_fifo_read   => rx_meta_fifo.rreq,
            rx_meta_fifo_full   => rx_meta_fifo.rfull,
            rx_meta_fifo_empty  => rx_meta_fifo.rempty,
            rx_meta_fifo_usedr  => rx_meta_fifo.rused,
            rx_meta_fifo_data   => rx_meta_fifo.rdata
        );

    -- Model of FX3's GPIF interface
    -- Clock domain: fx3_pclk (source)
    U_fx3_model : entity nuand.fx3_model(micro_dma)
        port map (
            fx3_pclk            => fx3_pclk,
            fx3_gpif            => fx3_gpif_i,
            fx3_ctl             => fx3_ctl_i,
            fx3_uart_rxd        => '0',
            fx3_uart_txd        => open,
            fx3_uart_cts        => open,
            fx3_rx_en           => '1',
            fx3_rx_meta_en      => '0',
            fx3_tx_en           => '0',
            fx3_tx_meta_en      => '0',
            eight_bit_mode_en   => '1',
            done                => open
        );

    -- Generate phase-shifted PLL clock
    U_fx3_pll : entity nuand.fx3_pll
        port map (
            refclk   => fx3_pclk,
            rst      => '0',
            outclk_0 => fx3_pclk_pll,
            locked   => open
        );

    rx_clock    <= not rx_clock  after RX_HALF_PERIOD ;


    -- Reset handler
    sys_rst <= '0' after 100 ns;

    -- RX Submodule
    U_rx : entity work.rx
        generic map (
            NUM_STREAMS            => adc_controls'length
        )
        port map (
            rx_reset               => sys_rst,
            rx_clock               => rx_clock,
            rx_enable              => rx_enable,

            meta_en                => '0',
            timestamp_reset        => open,
            usb_speed              => '0',
            rx_mux_sel             => to_unsigned(0, 3),
            rx_overflow_led        => open,
            rx_timestamp           => (others => '0'),

            -- Triggering
            trigger_arm            => '0',
            trigger_fire           => '0',
            trigger_master         => '0',
            trigger_line           => open,
            trigger_signal_sync_tb => trigger_signal_sync_tb,

            -- Packet FIFO
            packet_en              => '0',
            packet_control         => PACKET_CONTROL_DEFAULT,
            packet_ready           => open,

            -- 8-bit mode
            eight_bit_mode_en    => '1',

            -- Samples to host via FX3
            sample_fifo_rclock     => fx3_pclk_pll,
            sample_fifo_raclr      => not rx_enable,
            sample_fifo_rreq       => rx_sample_fifo.rreq,
            sample_fifo_rdata      => rx_sample_fifo.rdata,
            sample_fifo_rempty     => rx_sample_fifo.rempty,
            sample_fifo_rfull      => rx_sample_fifo.rfull,
            sample_fifo_rused      => rx_sample_fifo.rused,

            -- Mini expansion signals
            mini_exp               => "00",

            -- Metadata to host via FX3
            meta_fifo_rclock       => fx3_pclk_pll,
            meta_fifo_raclr        => not rx_enable,
            meta_fifo_rreq         => rx_meta_fifo.rreq,
            meta_fifo_rdata        => rx_meta_fifo.rdata,
            meta_fifo_rempty       => rx_meta_fifo.rempty,
            meta_fifo_rfull        => rx_meta_fifo.rfull,
            meta_fifo_rused        => rx_meta_fifo.rused,

            -- Digital Loopback Interface
            loopback_fifo_wenabled => open,
            loopback_fifo_wreset   => sys_rst,
            loopback_fifo_wclock   => rx_clock,
            loopback_fifo_wdata    => (others => '0'),
            loopback_fifo_wreq     => '0',
            loopback_fifo_wfull    => open,
            loopback_fifo_wused    => open,

            -- RFFE Interface
            adc_controls           => adc_controls,
            adc_streams            => adc_streams
        );

    -- ========================================================================
    -- Data converters
    -- ========================================================================

    process( rx_clock, sys_rst )
        variable count : integer range -2048 to 2047 := -2048;
    begin
        if( sys_rst = '1' ) then
            count := -2048;
            adc_controls <= (
                0 => (enable => ENABLE_CHANNEL_0, data_req => '1'),
                1 => (enable => ENABLE_CHANNEL_1, data_req => '1')
            );
        elsif( rising_edge(rx_clock) ) then
            for i in adc_controls'range loop
                adc_controls(i) <= (
                    enable   =>     adc_controls(i).enable,
                    data_req => not adc_controls(i).data_req );
                if( adc_controls(i).enable = '1') then
                    if( adc_streams(i).data_v = '1' ) then
                        adc_streams(i).data_i <= to_signed(count, 16);
                        adc_streams(i).data_q <= to_signed(-1-count, 16);
                        count := (count + 2048 + 257) mod 4096 - 2048;
                    end if;
                    adc_streams(i).data_v <= not adc_streams(i).data_v;
                end if;
            end loop;
        end if;
    end process;
    -- ========================================================================
    -- Processes
    -- ========================================================================

    -- FX3 GPIF bidirectional signal control
    -- Adapted from same process in bladerf-hosted.vhd
    register_gpif : process(sys_rst, fx3_pclk_pll)
    begin
        if( sys_rst = '1' ) then
            fx3_gpif_i          <= (others => 'Z');
            fx3_gpif.gpif_in    <= (others => 'Z');
        elsif( rising_edge(fx3_pclk_pll) ) then
            fx3_gpif.gpif_in    <= fx3_gpif_i;

            if( fx3_gpif.gpif_oe = '1' ) then
                fx3_gpif_i      <= fx3_gpif.gpif_out;
            else
                fx3_gpif_i      <= (others =>'Z');
            end if;
        end if;
    end process;

    -- FX3 CTL bidirectional signals
    -- Adapted from same generator in bladerf-hosted.vhd
    generate_ctl : for i in fx3_ctl_i'range generate
        fx3_ctl_i(i) <= fx3_gpif.ctl_out(i) when fx3_gpif.ctl_oe(i) = '1' else 'Z';
    end generate;

    fx3_gpif.ctl_in <= fx3_ctl_i;

    check_rx : process
        function expected_byte(sample : integer) return signed is
            variable rounded : integer;
        begin
            rounded := (sample + 2048 + 8) / 16 - 128;
            return to_signed(minimum(127, rounded), 8);
        end function;
        variable sample : integer;
        variable word   : std_logic_vector(31 downto 0);
    begin
        wait until rising_edge(trigger_signal_sync_tb);
        if ENABLE_CHANNEL_0 = '1' then
            sample := to_integer(adc_streams(0).data_i);
        else
            sample := to_integer(adc_streams(1).data_i);
        end if;
        for n in 1 to 2048 loop
            wait until rising_edge(fx3_pclk_pll) and fx3_gpif.gpif_oe = '1'
                       and rx_enable = '1';
            for pair in 0 to 1 loop
                word(16*pair+15 downto 16*pair) :=
                    std_logic_vector(expected_byte(-1-sample) & expected_byte(sample));
                sample := (sample + 2048 + 257) mod 4096 - 2048;
            end loop;
            assert fx3_gpif.gpif_out = word
                report "GPIF word " & integer'image(n) & ": expected " &
                       to_hstring(word) & ", got " & to_hstring(fx3_gpif.gpif_out)
                severity failure;
        end loop;
        report "Verified all 4096 signed 12-bit inputs on I and Q";
        verified <= true;
        wait;
    end process;

    watchdog : process
    begin
        wait for 1100 us;
        assert verified report "Incomplete SC8 rounding sweep" severity failure;
        wait;
    end process;
end architecture;
