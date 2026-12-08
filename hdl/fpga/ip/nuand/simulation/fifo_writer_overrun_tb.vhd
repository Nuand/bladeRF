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
use work.fifo_readwrite_p.all;

entity fifo_writer_overrun_tb is
    generic (STREAMS : positive := 2; CHANNELS : positive := 1;
             BITS : positive := 16);
end entity;

architecture test of fifo_writer_overrun_tb is
    signal clock : std_logic := '0';
    signal reset, enable, full, meta, packet_mode, filling : std_logic := '0';
    signal writing, led, sc8, sc12 : std_logic;
    signal used : unsigned(11 downto 0) := (others => '0');
    signal writes : natural := 0;
    signal word, last_word : std_logic_vector(32*STREAMS-1 downto 0);
    signal count : unsigned(63 downto 0);
    signal samples : sample_streams_t(0 to STREAMS-1) := (others => ZERO_SAMPLE);
    signal controls : sample_controls_t(samples'range) := (others => SAMPLE_CONTROL_DISABLE);
    signal done : boolean := false;
begin
    clock <= not clock after 5 ns when not done;
    sc8 <= '1' when BITS = 8 else '0';
    sc12 <= '1' when BITS = 12 else '0';
    lanes : for i in samples'range generate
        controls(i).enable <= '1' when (CHANNELS / (2**i)) mod 2 = 1 else '0';
    end generate;

    dut : entity work.fifo_writer
        generic map (NUM_STREAMS => STREAMS, FIFO_DATA_WIDTH => 32*STREAMS)
        port map (clock => clock, reset => reset, enable => enable, usb_speed => '0',
                  meta_en => meta, packet_en => packet_mode,
                  eight_bit_mode_en => sc8,
                  highly_packed_mode_en => sc12,
                  timestamp => (others => '0'), mini_exp => "00",
                  in_sample_controls => controls, in_samples => samples,
                  fifo_usedw => std_logic_vector(used), fifo_clear => open,
                  fifo_write => writing, fifo_full => full, fifo_data => word,
                  packet_control => PACKET_CONTROL_DEFAULT, packet_ready => open,
                  meta_fifo_full => '0', meta_fifo_usedw => (others => '0'),
                  meta_fifo_write => open, meta_fifo_data => open,
                  overflow_led => led, overflow_count => count,
                  overflow_duration => to_unsigned(8, 16));

    process(clock)
    begin
        if rising_edge(clock) then
            if reset = '1' then
                used <= (others => '0');
                writes <= 0;
            elsif writing = '1' and full = '0' then
                writes <= writes + 1;
                last_word <= word;
                if filling = '1' then
                    used <= used + 1;
                end if;
            end if;
        end if;
    end process;

    process
        variable failures, before : natural := 0;
        procedure tick(cycles : positive := 1) is
        begin
            for i in 1 to cycles loop
                wait until falling_edge(clock);
            end loop;
        end procedure;
        procedure valid(mask : natural) is
        begin
            for i in samples'range loop
                samples(i).data_v <= '1' when (mask / (2**i)) mod 2 = 1 else '0';
            end loop;
        end procedure;
        procedure check(ok : boolean; message_text : string) is
        begin
            if not ok then
                report message_text & ", count=" & integer'image(to_integer(count)) &
                       ", writes=" & integer'image(writes) severity warning;
                failures := failures + 1;
            end if;
        end procedure;
    begin
        reset <= '1';
        tick(3);
        reset <= '0';
        enable <= '1';
        tick(5);
        full <= '1';
        valid((2**STREAMS-1) - CHANNELS);
        tick(8);
        check(count = 0, "Disabled lanes or idle clocks counted");
        for i in 1 to 8 loop
            valid(CHANNELS);
            tick;
            valid(0);
            tick(2);
        end loop;
        tick(3);
        check(count = 1 and writes = 0, "One continuous full interval");
        check(led = '1', "Missing overrun LED");

        full <= '0';
        tick(8);
        full <= '1';
        tick(4);
        valid(CHANNELS);
        tick(2);
        valid(0);
        tick(4);
        check(count = 1, "Idle capacity change split loss");

        full <= '0';
        tick(8);
        valid(CHANNELS);
        tick(16);
        valid(0);
        tick(4);
        check(count = 1 and writes > 0, "Healthy packed data not accepted");
        full <= '1';
        tick(4);
        valid(CHANNELS);
        tick(3);
        valid(0);
        tick(4);
        check(count = 2, "Accepted data did not separate losses");

        enable <= '0';
        valid(CHANNELS);
        tick(8);
        check(count = 2, "Disabled input counted");
        enable <= '1';
        tick(8);
        check(count = 3, "New stream loss not counted");

        if STREAMS = 2 and CHANNELS /= 3 and BITS /= 12 then
            reset <= '1';
            full <= '0';
            valid(0);
            tick(3);
            reset <= '0';
            tick(5);
            valid(CHANNELS);
            tick(32/BITS+1);
            valid(0);
            tick;
            check(writes = 1, "Missing final FIFO slot");
            full <= '1';
            tick(6);
            check(count = 1, "Partial word discarded on full with idle input");
            full <= '0';
            tick(8);
            for i in samples'range loop
                samples(i).data_i <= to_signed(16, 16);
            end loop;
            valid(CHANNELS);
            tick(32/BITS);
            valid(0);
            tick(3);
            if BITS = 8 then
                check(writes = 2 and last_word = x"0001000100010001",
                      "Partial SC8 sample survived packer restart");
            else
                check(writes = 2 and last_word = x"0000001000000010",
                      "Partial SC16 sample survived packer restart");
            end if;
        end if;

        reset <= '1';
        tick(3);
        check(count = 0 and led = '0', "Reset did not clear overrun");
        full <= '0';
        meta <= '1';
        valid(0);
        reset <= '0';
        tick(8);
        valid(CHANNELS);
        tick(64);
        check(writes > 0 and count = 0, "Healthy metadata stream");
        filling <= '1';
        tick(25000);
        before := writes;
        tick(512);
        check(writes = before and used > 2048 and count = 1,
              "Metadata holdoff below FIFO full");
        reset <= '1';
        packet_mode <= '1';
        full <= '1';
        tick(3);
        reset <= '0';
        tick(16);
        check(count = 0, "Idle packet producer counted IQ inputs");
        assert failures = 0 report integer'image(failures) &
            " RX overrun checks failed" severity failure;
        report "PASS fifo_writer overrun events";
        done <= true;
        wait;
    end process;
end architecture;
