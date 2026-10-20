-- Copyright (c) 2026 Nuand LLC
--
-- This program is free software: you can redistribute it and/or modify
-- it under the terms of the GNU Affero General Public License as
-- published by the Free Software Foundation, either version 3 of the
-- License, or (at your option) any later version.
--
-- This program is distributed in the hope that it will be useful,
-- but WITHOUT ANY WARRANTY; without even the implied warranty of
-- MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
-- GNU Affero General Public License for more details.
--
-- You should have received a copy of the GNU Affero General Public License
-- along with this program.  If not, see <http://www.gnu.org/licenses/>.

library ieee ;
    use ieee.std_logic_1164.all ;

entity event_synchronizer is
  port (
    source_reset    :   in  std_logic ;
    source_clock    :   in  std_logic ;
    source_event    :   in  std_logic ;

    dest_reset      :   in  std_logic ;
    dest_clock      :   in  std_logic ;
    dest_event      :  out  std_logic
  ) ;
end entity ;

architecture arch of event_synchronizer is

    type source_state_t is record
        event_d : std_logic ;
        toggle  : std_logic ;
    end record ;

    constant SOURCE_RESET_STATE : source_state_t := (
        event_d => '0',
        toggle  => '0'
    ) ;

    type dest_state_t is record
        toggle_d : std_logic ;
        armed    : std_logic ;
        event    : std_logic ;
    end record ;

    constant DEST_RESET_STATE : dest_state_t := (
        toggle_d => '0',
        armed    => '0',
        event    => '0'
    ) ;

    signal source_current : source_state_t := SOURCE_RESET_STATE ;
    signal source_future  : source_state_t := SOURCE_RESET_STATE ;
    signal dest_current   : dest_state_t := DEST_RESET_STATE ;
    signal dest_future    : dest_state_t := DEST_RESET_STATE ;
    signal dest_toggle    : std_logic ;
    signal reset_any      : std_logic ;
    signal source_reset_sync : std_logic ;
    signal dest_reset_sync   : std_logic ;

begin

    reset_any <= source_reset or dest_reset ;

    U_source_reset : entity work.reset_synchronizer
      port map (
        clock => source_clock,
        async => reset_any,
        sync  => source_reset_sync
      ) ;

    U_dest_reset : entity work.reset_synchronizer
      port map (
        clock => dest_clock,
        async => reset_any,
        sync  => dest_reset_sync
      ) ;

    dest_event <= dest_current.event ;

    source_sync : process(source_clock, source_reset_sync)
    begin
        if( source_reset_sync = '1' ) then
            source_current <= SOURCE_RESET_STATE ;
        elsif( rising_edge(source_clock) ) then
            source_current <= source_future ;
        end if ;
    end process ;

    source_comb : process(all)
    begin
        source_future <= source_current ;
        source_future.event_d <= source_event ;

        if( source_event = '1' and source_current.event_d = '0' ) then
            source_future.toggle <= not source_current.toggle ;
        end if ;
    end process ;

    U_toggle_sync : entity work.synchronizer
      generic map (
        RESET_LEVEL => '0'
      ) port map (
        reset       => dest_reset_sync,
        clock       => dest_clock,
        async       => source_current.toggle,
        sync        => dest_toggle
      ) ;

    dest_sync : process(dest_clock, dest_reset_sync)
    begin
        if( dest_reset_sync = '1' ) then
            dest_current <= DEST_RESET_STATE ;
        elsif( rising_edge(dest_clock) ) then
            dest_current <= dest_future ;
        end if ;
    end process ;

    dest_comb : process(all)
    begin
        dest_future <= dest_current ;
        dest_future.event <= '0' ;

        if( dest_current.armed = '0' ) then
            dest_future.toggle_d <= dest_toggle ;
            dest_future.armed <= '1' ;
        elsif( dest_toggle /= dest_current.toggle_d ) then
            dest_future.toggle_d <= dest_toggle ;
            dest_future.event <= '1' ;
        end if ;
    end process ;

end architecture ;
