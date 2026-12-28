`timescale 1ns/1ps
module tb_paf8_nested;
    reg clk=0;always #10 clk=~clk;
    reg rst_n=0,rx_valid=0,rx_error=0;reg [7:0] rx_data=0;
    wire tx_valid;wire [7:0] tx_data,outputs;wire [2:0] dirs,state;wire quiet;
    paf8_core dut(.clk(clk),.rst_n(rst_n),.rx_valid(rx_valid),.rx_data(rx_data),.rx_error(rx_error),
        .tx_valid(tx_valid),.tx_data(tx_data),.tx_ready(1'b1),.pulse_out(outputs),.motor_dir(dirs),.state(state),.quiescent(quiet));
    reg [7:0] config_frame[0:254],oracle[0:32767],dir_oracle[0:32767],motion_frame[0:49],start_frame[0:7],stop_frame[0:3];
    integer elapsed=-1,scenario,checks=0;bit monitor=0,stopping=0;
    integer drain_until=-1;
    always @(posedge clk) begin
        if(dut.start_fire)begin elapsed=0;monitor=1;end
        else if(monitor)elapsed=elapsed+1;
        if(dut.stop_fire)begin
            monitor=0;stopping=1;drain_until=elapsed;
            // Preserve only the active-low run already present before STOP.
            if(elapsed>0 && !oracle[elapsed-1][7])
                while(drain_until<32768 && !oracle[drain_until][7])drain_until=drain_until+1;
        end else if(stopping) elapsed=elapsed+1;
        #1;
        if(monitor && elapsed<32768 && outputs!==oracle[elapsed])$fatal(1,"Nested oracle case=%0d tick=%0d actual=%02x expected=%02x",scenario,elapsed,outputs,oracle[elapsed]);
        if(monitor && elapsed<32768 && dirs!==dir_oracle[elapsed][2:0])$fatal(1,"DIR case=%0d tick=%0d actual=%x expected=%x",scenario,elapsed,dirs,dir_oracle[elapsed]);
        if(stopping && outputs!==(elapsed<drain_until ? 8'h2a : 8'haa))
            $fatal(1,"Nested STOP waveform mismatch at %0d",elapsed);
    end
    task automatic byte_in(input reg[7:0] b);
        @(negedge clk);rx_data=b;rx_valid=1;@(negedge clk);rx_valid=0;
    endtask
    task automatic config_run;
        stopping=0;
        for(integer q=0;q<255;q=q+1)byte_in(config_frame[q]);
        repeat(100)@(negedge clk);if(state!=1)$fatal(1,"Nested CONFIG rejected");
        for(integer q=0;q<50;q=q+1)byte_in(motion_frame[q]);
        repeat(100)@(negedge clk);if(!dut.motion_ready)$fatal(1,"MOTION rejected");
        for(integer q=0;q<8;q=q+1)byte_in(start_frame[q]);
    endtask
    initial begin
        $readmemh("host_start.hex",start_frame);$readmemh("host_stop.hex",stop_frame);
        repeat(5)@(negedge clk);rst_n=1;repeat(5)@(negedge clk);
        for(scenario=0;scenario<55;scenario=scenario+1)begin
            monitor=0;
            $readmemh($sformatf("nested_config_%0d.hex",scenario),config_frame);
            $readmemh($sformatf("nested_motion_%0d.hex",scenario),motion_frame);
            $readmemh($sformatf("nested_dirs_%0d.hex",scenario),dir_oracle);
            $readmemh($sformatf("nested_expected_%0d.hex",scenario),oracle);
            config_run();repeat(32770)@(negedge clk);
            if(state!=3 || !quiet)$fatal(1,"Nested task did not complete");checks=checks+1;
        end
        // STOP in each phase, including a live reverse pulse. No delayed
        // direction toggle or scheduled pulse may resume after STOP.
        for(integer phase_test=0;phase_test<5;phase_test=phase_test+1)begin
            monitor=0;scenario=8;
            $readmemh("nested_config_8.hex",config_frame);$readmemh("nested_motion_8.hex",motion_frame);
            $readmemh("nested_expected_8.hex",oracle);$readmemh("nested_dirs_8.hex",dir_oracle);
            config_run();
            case(phase_test)
             0: repeat(20)@(negedge clk);
             1: wait(dut.asserted[0]);
             2: wait(dut.asserted[1]);
             3: wait(dut.return_asserted);
             4: wait(dut.asserted[2]);
            endcase
            for(integer q=0;q<4;q=q+1)byte_in(stop_frame[q]);
            repeat(500)@(negedge clk);if(state!=0||!quiet)$fatal(1,"STOP phase %0d failed",phase_test);checks=checks+1;
        end
        // CONFIG alone cannot START; invalid checksum cannot arm motion.
        monitor=0;stopping=0;
        for(integer q=0;q<255;q=q+1)byte_in(config_frame[q]);repeat(100)@(negedge clk);
        for(integer q=0;q<8;q=q+1)byte_in(start_frame[q]);repeat(100)@(negedge clk);
        if(state!=1 || outputs!==8'haa)$fatal(1,"START bypassed motion barrier");checks=checks+1;
        motion_frame[49]=motion_frame[49]^1;
        for(integer q=0;q<50;q=q+1)byte_in(motion_frame[q]);repeat(100)@(negedge clk);
        if(dut.motion_ready)$fatal(1,"Bad motion checksum accepted");checks=checks+1;
        motion_frame[49]=motion_frame[49]^1;
        config_run();repeat(32770)@(negedge clk);if(state!=3||!quiet)$fatal(1,"Restart after stop/invalid packet failed");checks=checks+1;
        $display("PAF8_NESTED_PASS cases=%0d (55 schedules + 5 phase STOPs + arming/checksum/restart)",checks);$finish;
    end
    initial begin #100000000;$fatal(1,"Nested timeout");end
endmodule
