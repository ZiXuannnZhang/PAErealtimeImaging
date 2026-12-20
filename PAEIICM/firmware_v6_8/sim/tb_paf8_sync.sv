`timescale 1ns/1ps
module tb_paf8_sync;
 reg clk=0;always #10 clk=~clk;
 reg rst_n=0,rx_valid=0,rx_error=0;reg[7:0]rx_data=0;
 wire tx_valid;wire[7:0]tx_data,outputs;wire[2:0]dirs,state;wire quiet;
 paf8_core dut(.clk(clk),.rst_n(rst_n),.rx_valid(rx_valid),.rx_data(rx_data),.rx_error(rx_error),
 .tx_valid(tx_valid),.tx_data(tx_data),.tx_ready(1'b1),.pulse_out(outputs),.motor_dir(dirs),.state(state),.quiescent(quiet));
 reg[7:0] config_frame[0:254],motion_frame[0:81],start_frame[0:7],stop_frame[0:3],oracle[0:32767],dir_oracle[0:32767];
 reg[63:0]end_tick[0:0];integer elapsed=-1,scenario,checks=0;bit monitor=0;
 always @(posedge clk)begin
  if(dut.start_fire)begin elapsed=0;monitor=1;end else if(monitor)elapsed=elapsed+1;
  if(dut.stop_fire)monitor=0;
  #1;
  if(monitor && elapsed<32768)begin
   if(outputs!==oracle[elapsed] || dirs!==dir_oracle[elapsed][2:0])$fatal(1,"Sync waveform/DIR case %0d tick %0d",scenario,elapsed);
   if(elapsed<end_tick[0] && (state!=2 || quiet))$fatal(1,"Premature DONE during acquisition case %0d tick %0d",scenario,elapsed);
   if(elapsed>end_tick[0]+2 && (state!=3 || !quiet))$fatal(1,"Missing finite completion case %0d tick %0d",scenario,elapsed);
  end
 end
 task automatic byte_in(input reg[7:0]b);
  @(negedge clk);rx_data=b;rx_valid=1;@(negedge clk);rx_valid=0;
 endtask
 task automatic load_case(input integer n);
  scenario=n;monitor=0;
  $readmemh($sformatf("sync_config_%0d.hex",n),config_frame);$readmemh($sformatf("sync_motion_%0d.hex",n),motion_frame);
  $readmemh($sformatf("sync_expected_%0d.hex",n),oracle);$readmemh($sformatf("sync_dirs_%0d.hex",n),dir_oracle);$readmemh($sformatf("sync_end_%0d.hex",n),end_tick);
 endtask
 task automatic run_case;
  for(integer q=0;q<255;q=q+1)byte_in(config_frame[q]);repeat(100)@(negedge clk);
  if(state!=1)$fatal(1,"Sync CONFIG rejected");
  for(integer q=0;q<motion_frame[2]+4;q=q+1)byte_in(motion_frame[q]);repeat(100)@(negedge clk);
  if(!dut.motion_ready || dut.run_end!=end_tick[0])$fatal(1,"Extended MOTION rejected/wrong deadline");
  for(integer q=0;q<8;q=q+1)byte_in(start_frame[q]);
 endtask
 initial begin
  $readmemh("host_start.hex",start_frame);$readmemh("host_stop.hex",stop_frame);
  repeat(5)@(negedge clk);rst_n=1;repeat(5)@(negedge clk);
  for(integer n=0;n<164;n=n+1)begin load_case(n);run_case();repeat(32770)@(negedge clk);checks=checks+1;end
  // A single STEP ends well before its cycle. STOP during that silent tail
  // must cancel the completion countdown and must not later transition DONE.
  load_case(54);run_case();wait(elapsed==130);
  if(|dut.channel_busy || !dut.completion_busy || state!=2)$fatal(1,"Silent acquisition tail not held RUNNING");
  for(integer q=0;q<4;q=q+1)byte_in(stop_frame[q]);repeat(400)@(negedge clk);
  if(state!=0 || !quiet || dut.completion_busy)$fatal(1,"STOP did not cancel completion timer");checks=checks+1;
  load_case(54);run_case();repeat(32770)@(negedge clk);checks=checks+1;
  // A damaged or zero completion deadline must not arm the extended mode.
  monitor=0;for(integer q=0;q<255;q=q+1)byte_in(config_frame[q]);repeat(100)@(negedge clk);
  motion_frame[57]=motion_frame[57]^1;
  for(integer q=0;q<motion_frame[2]+4;q=q+1)byte_in(motion_frame[q]);repeat(100)@(negedge clk);
  if(dut.motion_ready)$fatal(1,"Bad sync checksum armed motion");checks=checks+1;
  for(integer q=49;q<57;q=q+1)motion_frame[q]=0;
  motion_frame[57]=0;for(integer q=0;q<57;q=q+1)motion_frame[57]=motion_frame[57]+motion_frame[q];
  for(integer q=0;q<motion_frame[2]+4;q=q+1)byte_in(motion_frame[q]);repeat(100)@(negedge clk);
  if(dut.motion_ready)$fatal(1,"Zero sync deadline armed motion");checks=checks+1;
  // Stop inside a group, then restart: group counters cannot leak between runs.
  load_case(60);run_case();wait(elapsed==140);
  for(integer q=0;q<4;q=q+1)byte_in(stop_frame[q]);repeat(400)@(negedge clk);
  if(state!=0 || !quiet || dut.completion_busy)$fatal(1,"Grouped STOP failed");checks=checks+1;
  load_case(60);run_case();repeat(32770)@(negedge clk);checks=checks+1;
  monitor=0;
  for(integer field=57;field<=61;field=field+4)begin
   load_case(60);for(integer q=0;q<255;q=q+1)byte_in(config_frame[q]);repeat(100)@(negedge clk);
   for(integer q=field;q<field+4;q=q+1)motion_frame[q]=0;
   motion_frame[65]=0;for(integer q=0;q<65;q=q+1)motion_frame[65]=motion_frame[65]+motion_frame[q];
   for(integer q=0;q<66;q=q+1)byte_in(motion_frame[q]);repeat(100)@(negedge clk);
   if(dut.motion_ready)$fatal(1,"Zero group size/gap armed motion");checks=checks+1;
  end
  // v6: independently reject each zero group size/gap before START.
  for(integer field=57;field<=77;field=field+4)begin
   load_case(110);for(integer q=0;q<255;q=q+1)byte_in(config_frame[q]);repeat(100)@(negedge clk);
   for(integer q=field;q<field+4;q=q+1)motion_frame[q]=0;
   motion_frame[81]=0;for(integer q=0;q<81;q=q+1)motion_frame[81]=motion_frame[81]+motion_frame[q];
   for(integer q=0;q<82;q=q+1)byte_in(motion_frame[q]);repeat(100)@(negedge clk);
   if(dut.motion_ready)$fatal(1,"Zero all-axis size/gap armed motion field=%0d g0=%0d gap0=%0d g1=%0d gap1=%0d g2=%0d gap2=%0d valid=%0d",field,dut.word32(54),dut.word32(58),dut.word32(62),dut.word32(66),dut.word32(70),dut.word32(74),dut.grouping_valid);checks=checks+1;
  end
  // STOP/restart in a v6 task cannot retain positioning group counters.
  load_case(122);run_case();wait(elapsed==220);
  for(integer q=0;q<4;q=q+1)byte_in(stop_frame[q]);repeat(400)@(negedge clk);
  if(state!=0||!quiet)$fatal(1,"v6 STOP failed");checks=checks+1;
  load_case(122);run_case();repeat(32770)@(negedge clk);checks=checks+1;
  $display("PAF8_SYNC_PASS checks=%0d (164 schedules, grouped STOP/restart and invalid packets)",checks);$finish;
 end
 initial begin #200000000;$fatal(1,"Sync simulation timeout");end
endmodule
