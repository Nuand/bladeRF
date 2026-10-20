library ieee ;
    use ieee.std_logic_1164.all ;

entity handshake is
  generic (
    DATA_WIDTH      :       positive        := 32
  ) ;
  port (
    source_reset    :   in  std_logic ;
    source_clock    :   in  std_logic ;
    source_data     :   in  std_logic_vector(DATA_WIDTH-1 downto 0) ;

    dest_reset      :   in  std_logic ;
    dest_clock      :   in  std_logic ;
    dest_data       :   out std_logic_vector(DATA_WIDTH-1 downto 0) ;
    dest_req        :   in  std_logic ;
    dest_ack        :   out std_logic
  ) ;
end entity ;

architecture arch of handshake is

    -- Holding flops for bus at the request time
    signal source_holding   :   std_logic_vector(source_data'range) ;

    -- Source req and ack signals
    signal source_req       :   std_logic ;
    signal source_ack       :   std_logic ;

    -- Synchronization signal for destination
    signal dest_ack_sync    :   std_logic ;

begin

    U_sync_req : entity work.synchronizer
      generic map (
        RESET_LEVEL     =>  '0'
      ) port map (
        reset           =>  source_reset,
        clock           =>  source_clock,
        async           =>  dest_req,
        sync            =>  source_req
      ) ;

    dest_ack <= dest_ack_sync ;
    U_sync_ack : entity work.synchronizer
      generic map (
        RESET_LEVEL     =>  '0'
      ) port map (
        reset           =>  dest_reset,
        clock           =>  dest_clock,
        async           =>  source_ack,
        sync            =>  dest_ack_sync
      ) ;

    dest_data <= source_holding ;
    grab_source : process(source_reset, source_clock)
        variable prev_req : std_logic := '0' ;
    begin
        if( source_reset = '1' ) then
            source_holding <= (others =>'0') ;
            source_ack <= '0' ;
            prev_req := '0' ;
        elsif( rising_edge(source_clock) ) then
            if( prev_req = '0' and source_req = '1' and source_ack = '0' ) then
                source_holding <= source_data ;
                source_ack <= '1' ;
            elsif( source_req = '0' and source_ack = '1' ) then
                source_ack <= '0' ;
            end if ;
            prev_req := source_req ;
        end if ;
    end process ;

end architecture ;


library ieee ;
    use ieee.std_logic_1164.all ;
    use ieee.numeric_std.all ;

entity handshake_sync is
  generic (
    DATA_WIDTH      :       positive        := 32 ;
    RESET_VALUE     :       natural         := 0
  ) ;
  port (
    source_reset    :   in  std_logic ;
    source_clock    :   in  std_logic ;
    source_data     :   in  std_logic_vector(DATA_WIDTH-1 downto 0) ;

    dest_reset      :   in  std_logic ;
    dest_clock      :   in  std_logic ;
    dest_data       :   out std_logic_vector(DATA_WIDTH-1 downto 0)
  ) ;
end entity ;

architecture arch of handshake_sync is

    type state_t is record
        data        : std_logic_vector(DATA_WIDTH-1 downto 0) ;
        request     : std_logic ;
    end record ;

    constant RESET_STATE : state_t := (
        data        => std_logic_vector(to_unsigned(RESET_VALUE, DATA_WIDTH)),
        request     => '0'
    ) ;

    signal current          : state_t := RESET_STATE ;
    signal future           : state_t ;
    signal handshake_data   : std_logic_vector(DATA_WIDTH-1 downto 0) ;
    signal handshake_ack    : std_logic ;
    signal reset_any        : std_logic ;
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

    dest_data <= current.data ;

    next_state : process(all)
    begin
        future <= current ;
        future.request <= not handshake_ack ;

        if handshake_ack = '1' then
            future.data <= handshake_data ;
        end if ;
    end process ;

    update_state : process(dest_reset_sync, dest_clock)
    begin
        if dest_reset_sync = '1' then
            current <= RESET_STATE ;
        elsif rising_edge(dest_clock) then
            current <= future ;
        end if ;
    end process ;

    U_handshake : entity work.handshake
      generic map (
        DATA_WIDTH   => DATA_WIDTH
      ) port map (
        source_reset => source_reset_sync,
        source_clock => source_clock,
        source_data  => source_data,

        dest_reset   => dest_reset_sync,
        dest_clock   => dest_clock,
        dest_data    => handshake_data,
        dest_req     => current.request,
        dest_ack     => handshake_ack
      ) ;

end architecture ;
