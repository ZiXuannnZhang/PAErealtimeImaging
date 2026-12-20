`timescale 1ns/1ps
// Full physical UART test at the actual 434-clocks/bit line rate. Request
// vectors come from PAimage's C++ compile()/frame(), not a second encoder.
module tb_paf8_uart;
    reg clk=0; always #10 clk=~clk;
    reg rst_n=0, rxd=1;
    wire txd,beep,alarm; wire [7:0] outputs; wire [2:0] dirs,address; wire [1:0] led;
    paf8_top dut(.clk(clk),.rst_n(rst_n),.uart_rxd(rxd),.uart_txd(txd),
        .pulse_out(outputs),.motor_dir(dirs),.led(led),.beep(beep),.switch_addr(address),.laser_alarm(alarm));
    reg [7:0] config_frame[0:254], start_frame[0:7], cap_frame[0:3],status_frame[0:3],stop_frame[0:3];
    reg [7:0] replies[0:2047]; integer nr=0, checks=0;
    // Independent receiver: sample serial line directly, not the RTL RX.
    initial forever begin
        reg [7:0] b;
        @(negedge txd); repeat(217) @(posedge clk); #1;
        if(txd!==0) $fatal(1,"TX start bit");
        for(integer i=0;i<8;i=i+1) begin repeat(434) @(posedge clk); #1; b[i]=txd; end
        repeat(434) @(posedge clk); #1;
        if(txd!==1) $fatal(1,"TX stop bit");
        replies[nr]=b; nr=nr+1;
    end
    task automatic serial_byte(input reg [7:0] b,input bit bad_stop=0);
        @(negedge clk); rxd=0; repeat(434) @(negedge clk);
        for(integer i=0;i<8;i=i+1) begin rxd=b[i]; repeat(434) @(negedge clk); end
        rxd=!bad_stop; repeat(434) @(negedge clk); rxd=1;
    endtask
    task automatic save_reply(input string name,input integer size,input reg [7:0] cmd);
        integer timeout,fd; reg [7:0] sum;
        timeout=0;
        while(nr<size && timeout<250000) begin @(negedge clk); timeout=timeout+1; end
        if(nr!=size || replies[0]!=8'h55 || replies[1]!=cmd || replies[2]!=size-4)
            $fatal(1,"UART response %s header/length nr=%0d",name,nr);
        sum=0; for(integer i=0;i<size-1;i=i+1) sum=sum+replies[i];
        if(sum!=replies[size-1]) $fatal(1,"UART response checksum");
        fd=$fopen(name,"w"); for(integer i=0;i<size;i=i+1) $fdisplay(fd,"%02x",replies[i]); $fclose(fd);
        checks=checks+1; repeat(600) @(negedge clk); nr=0;
    endtask
    reg [7:0] oracle[0:32767],dir_oracle[0:32767],motion_frame[0:81],aux_frame[0:20];
    reg [7:0] mux_oracle[0:32767],alarm_oracle[0:32767];
    reg [63:0] expected_end[0:0];
    integer elapsed=-1;bit monitor=0;
    always @(posedge clk) begin
        #1;
        if(monitor)begin
            if(elapsed<0 && outputs!==8'haa)elapsed=10;
            else if(elapsed>=0)elapsed=elapsed+1;
            if(elapsed>=0&&elapsed<32768)begin
                if(outputs!==oracle[elapsed])$fatal(1,"UART pulse oracle tick=%0d actual=%x expected=%x",elapsed,outputs,oracle[elapsed]);
                if(dirs!==dir_oracle[elapsed][2:0])$fatal(1,"UART direction oracle tick=%0d",elapsed);
                if(alarm!==alarm_oracle[elapsed][0])$fatal(1,"UART alarm tick=%0d",elapsed);
                if(elapsed<expected_end[0] && address!==mux_oracle[elapsed][2:0])$fatal(1,"UART mux tick=%0d actual=%d expected=%d",elapsed,address,mux_oracle[elapsed]);
                if(elapsed>expected_end[0]+3 && address!==0)$fatal(1,"UART mux DONE reset");
            end
        end
    end
    initial begin
        $readmemh("host_config.hex",config_frame); $readmemh("host_start.hex",start_frame);
        $readmemh("host_cap.hex",cap_frame); $readmemh("host_status.hex",status_frame); $readmemh("host_stop.hex",stop_frame);
        $readmemh("host_motion.hex",motion_frame);$readmemh("host_expected.hex",oracle);$readmemh("host_dirs.hex",dir_oracle);
        $readmemh("host_aux.hex",aux_frame);$readmemh("host_mux.hex",mux_oracle);$readmemh("host_alarm.hex",alarm_oracle);$readmemh("host_end.hex",expected_end);
        repeat(10) @(negedge clk); rst_n=1; repeat(20) @(negedge clk);
        if(outputs!==0 || dirs!==0) $fatal(1,"Power-on output");
        for(integer i=0;i<4;i=i+1) serial_byte(cap_frame[i]); save_reply("rtl_cap.hex",18,8'hB8);
        if(beep!==0)$fatal(1,"Capability query must be silent");
        for(integer i=0;i<255;i=i+1) serial_byte(config_frame[i]); save_reply("rtl_config_ack.hex",5,8'hA0);
        if(outputs!==8'haa || dirs!==5) $fatal(1,"UART config mapping or premature output");
        if(beep!==0)$fatal(1,"Partial configuration must be silent");
        for(integer i=0;i<aux_frame[2]+4;i=i+1) serial_byte(aux_frame[i]);save_reply("rtl_aux_ack.hex",5,8'hA0);
        if(beep!==0||alarm!==0||address!==0)$fatal(1,"AUX alone cannot start outputs");
        for(integer i=0;i<82;i=i+1)serial_byte(motion_frame[i]);save_reply("rtl_motion_ack.hex",5,8'hA0);
        if(beep!==1)$fatal(1,"Full configuration must sound confirmation");
        monitor=1;
        for(integer i=0;i<8;i=i+1) serial_byte(start_frame[i]); save_reply("rtl_start_ack.hex",5,8'hA0);
        repeat(120000) @(negedge clk);
        for(integer i=0;i<4;i=i+1) serial_byte(status_frame[i]); save_reply("rtl_done.hex",43,8'hB9);
        for(integer i=0;i<4;i=i+1) serial_byte(stop_frame[i]); save_reply("rtl_stop_ack.hex",5,8'hA0);
        for(integer i=0;i<4;i=i+1) serial_byte(status_frame[i]); save_reply("rtl_stopped.hex",43,8'hB9);
        // Bad framing and sustained break must not become a command.
        serial_byte(8'h55,1); repeat(500) @(negedge clk); save_reply("rtl_framing_error.hex",6,8'hAF);
        rxd=0; repeat(10000) @(negedge clk); rxd=1; repeat(40000) @(negedge clk); nr=0;
        for(integer i=0;i<4;i=i+1) serial_byte(cap_frame[i]); save_reply("rtl_cap_recovery.hex",18,8'hB8);
        if(outputs!==8'haa) $fatal(1,"Framing error changed outputs");
        $display("PAF8_UART_PASS checks=%0d; v6 all-axis grouped STEP, independent lasers, capture tail, scan directions, return and rotation checked",checks); $finish;
    end
    initial begin #100000000; $fatal(1,"UART simulation timeout"); end
endmodule
