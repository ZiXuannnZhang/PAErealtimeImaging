`timescale 1ns/1ps
// DIR changes are scheduled before the associated STEP edge. The host supplies
// checked, finite burst geometry; no frequency-dependent host timing is used.
module paf8_scan_direction(
 input wire clk,rst_n,start,stop,enable,clear,
 input wire [63:0] delay_ticks,inner_stride,outer_stride,
 input wire [31:0] inner_count,outer_count,
 output reg reversed
);
 reg waiting,first;
 reg [63:0] ticks;
 reg [31:0] inner_left,outer_left;
 always @(posedge clk or negedge rst_n) begin
  if(!rst_n) begin waiting<=0;reversed<=0;ticks<=0;first<=1;inner_left<=0;outer_left<=0;end
  else if(clear)begin waiting<=0;reversed<=0;end
  else if(stop) waiting<=0; // Keep DIR stable while STOP deasserts STEP.
  else if(start) begin
   reversed<=0;first<=1;waiting<=enable;ticks<=delay_ticks-1'b1;
   inner_left<=inner_count-1'b1;outer_left<=outer_count-1'b1;
   if(delay_ticks==0)begin
    first<=0;
    if(inner_count>1)begin inner_left<=inner_count-2; ticks<=inner_stride-1'b1;end
    else if(outer_count>1)begin outer_left<=outer_count-2;ticks<=outer_stride-1'b1;end
    else waiting<=0;
   end
  end else if(waiting) begin
   if(ticks!=0)ticks<=ticks-1'b1;
   else begin
    if(!first)reversed<=!reversed;first<=0;
    if(inner_left!=0)begin inner_left<=inner_left-1'b1;ticks<=inner_stride-1'b1;end
    else if(outer_left!=0)begin outer_left<=outer_left-1'b1;inner_left<=inner_count-1'b1;ticks<=outer_stride-1'b1;end
    else waiting<=0;
   end
  end
 end
endmodule

module paf8_return_direction(
 input wire clk,rst_n,start,stop,enable,clear,
 input wire [63:0] delay_ticks,width_ticks,gap_ticks,
 input wire [31:0] repeats,
 output reg reversed,output wire busy
);
 reg [1:0] phase;reg [63:0] ticks;reg [31:0] left;
 assign busy=phase!=0;
 always @(posedge clk or negedge rst_n) begin
  if(!rst_n)begin phase<=0;reversed<=0;ticks<=0;left<=0;end
  else if(clear)begin phase<=0;reversed<=0;end
  else if(stop)begin phase<=0;end // Preserve direction at an interrupted edge.
  else if(start)begin
   reversed<=0;left<=repeats-1'b1;phase<=enable?1:0;ticks<=delay_ticks-1'b1;
  end else if(phase!=0)begin
   if(ticks!=0)ticks<=ticks-1'b1;
   else if(phase==1)begin reversed<=1;phase<=2;ticks<=width_ticks-1'b1;end
   else begin
    reversed<=0;
    if(left!=0)begin left<=left-1'b1;phase<=1;ticks<=gap_ticks-1'b1;end
    else phase<=0;
   end
  end
 end
endmodule
