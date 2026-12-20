`timescale 1ns/1ps
// Production core, 50 MHz real clock and 100/200 Hz unscaled laser settings.
// Scenario 0 is the long offline fixture (observe first 45 ms).
// Scenarios 1/2 shorten travel and run through full DONE; case 2 adds 200 Hz.
module tb_laser_frequency_audit;
 reg clk=0;always #10 clk=~clk;
 reg rst_n=0,rx_valid=0,rx_error=0;reg[7:0]rx_data=0;
 wire tx_valid;wire[7:0]tx_data,outputs;wire[2:0]dirs,state;wire quiet;
 paf8_core dut(.clk(clk),.rst_n(rst_n),.rx_valid(rx_valid),.rx_data(rx_data),.rx_error(rx_error),
   .tx_valid(tx_valid),.tx_data(tx_data),.tx_ready(1'b1),.pulse_out(outputs),.motor_dir(dirs),.state(state),.quiescent(quiet));
 reg[7:0] config_frame[0:254],motion_frame[0:81],start_frame[0:7];
 reg[63:0] meta[0:40];
 longint signed elapsed=-1,last_rise[0:7],first_rise[0:7];
 longint unsigned edge_count[0:7],min_period[0:7],max_period[0:7];
 reg[7:0] previous=0;bit monitor=0;integer scenario,edge_log;longint unsigned stop_tick;
 always @(posedge clk)begin
   if(dut.start_fire)begin
     elapsed=0;monitor=1;previous=0;
     for(integer a=0;a<8;a=a+1)begin last_rise[a]=-1;first_rise[a]=-1;edge_count[a]=0;min_period[a]='1;max_period[a]=0;end
   end else if(monitor)elapsed=elapsed+1;
   #1;
   if(monitor)begin
     for(integer a=3;a<=6;a=a+1)begin
       if(!meta[1+a*5] && outputs[a])$fatal(1,"Disabled laser asserted: case %0d lane %0d",scenario,a);
       if(outputs[a]&&!previous[a])begin
         if(!meta[1+a*5])$fatal(1,"Disabled laser rising edge");
         if(last_rise[a]>=0)begin
           if(elapsed-last_rise[a]!=meta[2+a*5])$fatal(1,"Laser period changed: case %0d lane %0d tick %0d interval %0d expected %0d",scenario,a,elapsed,elapsed-last_rise[a],meta[2+a*5]);
           if(elapsed-last_rise[a]<min_period[a])min_period[a]=elapsed-last_rise[a];
           if(elapsed-last_rise[a]>max_period[a])max_period[a]=elapsed-last_rise[a];
         end else begin
           if(elapsed!=meta[4+a*5])$fatal(1,"Laser first delay mismatch");first_rise[a]=elapsed;
         end
         last_rise[a]=elapsed;edge_count[a]=edge_count[a]+1;
         $fdisplay(edge_log,"%0d,%0d,%0d,%.6f",scenario,a,elapsed,elapsed/50000.0);
       end
       if(!outputs[a]&&previous[a])begin
         if(elapsed-last_rise[a]!=meta[3+a*5])$fatal(1,"Laser pulse width changed");
       end
     end
     previous=outputs;
     if(scenario>0&&elapsed<meta[0]&&(state!=2||quiet))$fatal(1,"Premature completion");
   end
 end
 task automatic byte_in(input reg[7:0]b);
   @(negedge clk);rx_data=b;rx_valid=1;@(negedge clk);rx_valid=0;
 endtask
 initial begin
   edge_log=$fopen("laser_edges.csv","w");$fdisplay(edge_log,"case,lane,rise_tick,rise_ms");
   for(integer n=0;n<3;n=n+1)begin
     scenario=n;monitor=0;rst_n=0;repeat(5)@(negedge clk);rst_n=1;repeat(5)@(negedge clk);
     $readmemh($sformatf("audit_config_%0d.hex",n),config_frame);
     $readmemh($sformatf("audit_motion_%0d.hex",n),motion_frame);
     $readmemh($sformatf("audit_start_%0d.hex",n),start_frame);
     $readmemh($sformatf("audit_meta_%0d.hex",n),meta);
     for(integer q=0;q<255;q=q+1)byte_in(config_frame[q]);repeat(100)@(negedge clk);
     if(state!=1)$fatal(1,"CONFIG rejected");
     for(integer q=0;q<82;q=q+1)byte_in(motion_frame[q]);repeat(100)@(negedge clk);
     if(!dut.motion_ready||dut.run_end!=meta[0])$fatal(1,"MOTION rejected/wrong run end");
     for(integer a=3;a<=6;a=a+1)if(meta[1+a*5])begin
       if(dut.period[a]!=meta[2+a*5]||dut.width[a]!=meta[3+a*5]||dut.count[a]!=meta[5+a*5])$fatal(1,"Laser config decoded incorrectly");
       if(dut.inner_count[a]!=1||dut.outer_count[a]!=1)$fatal(1,"Laser coupled to movement repetitions");
     end
     for(integer q=0;q<8;q=q+1)byte_in(start_frame[q]);
     wait(monitor);stop_tick=n==0?2250000:meta[0]+10;
     wait(elapsed>=stop_tick);@(negedge clk);
     for(integer a=3;a<=6;a=a+1)if(meta[1+a*5])begin
       if(edge_count[a]!=(n==0?5:meta[5+a*5]))$fatal(1,"Wrong laser count: case %0d lane %0d got %0d",n,a,edge_count[a]);
       $display("CASE %0d LASER lane=%0d pulses=%0d min_period_ticks=%0d max_period_ticks=%0d width_ticks=%0d",n,a,edge_count[a],min_period[a],max_period[a],meta[3+a*5]);
     end
     if(n>0&&(state!=3||!quiet||outputs!=0))$fatal(1,"Full task did not complete with all outputs idle");
     if(n>0&&(dut.emitted[0]!=64||dut.emitted[1]!=2||dut.return_emitted!=1||dut.emitted[2]!=1))$fatal(1,"Did not exercise all four scans, translation/return/rotation");
     $display("CASE %0d PASS at tick %0d",n,elapsed);monitor=0;
   end
   $fclose(edge_log);$display("LASER_RTL_AUDIT_PASS: unscaled 50 MHz, 100 Hz laser continuous across movement; independent 200 Hz laser");$finish;
 end
 initial begin #1000000000;$fatal(1,"Audit timeout");end
endmodule
