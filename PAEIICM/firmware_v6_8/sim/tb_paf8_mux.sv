`timescale 1ns/1ps
module tb_paf8_mux;
    reg clk=0;always #10 clk=~clk;
    reg rst_n=0,stop=0,clear=0,start=0,enable=1,trigger=0;
    reg [31:0] first_ticks=1,slot_ticks=1;
    wire [2:0] address;wire busy;
    integer checks=0,expected;
    paf8_mux dut(.*);
    task check(input bit ok,input string label);
        checks++;if(!ok)$fatal(1,"%s",label);
    endtask
    task arm(input integer d,input integer h);
        @(negedge clk);first_ticks=d+h;slot_ticks=h;trigger=1;
        @(posedge clk);#1;check(address==0&&busy,"DAQ selects first address immediately");
        @(negedge clk);trigger=0;
    endtask
    initial begin
        repeat(2)@(negedge clk);rst_n=1;
        for(integer d=0;d<=9;d++)for(integer h=1;h<=5;h++)begin
            arm(d,h);
            for(integer t=1;t<=d+8*h+3;t++)begin
                @(posedge clk);#1;
                expected=(t<d||t>=d+8*h)?0:(t-d)/h;
                check(address==expected[2:0],"each address edge matches D+nH");
                check(busy==(t<d+8*h),"busy ends at D+8H and parks at 000");
                @(negedge clk);
            end
        end
        // STOP must cancel both the initial wait and every address's hold.
        for(integer t=0;t<21;t++)begin
            arm(5,2);
            repeat(t)@(negedge clk);
            stop=1;trigger=1;
            @(posedge clk);#1;check(!busy&&address==0,"STOP wins over trigger at every phase");
            @(negedge clk);stop=0;trigger=0;
            repeat(3)@(negedge clk);check(!busy&&address==0,"stopped countdown cannot resume");
        end
        arm(5,2);clear=1;@(posedge clk);#1;check(!busy&&address==0,"CONFIG clears pending first interval");
        @(negedge clk);clear=0;
        arm(5,2);enable=0;@(posedge clk);#1;check(!busy&&address==0,"disabled selector remains on first address");
        @(negedge clk);enable=1;
        arm(5,2);rst_n=0;#1;check(!busy&&address==0,"async reset returns first address");
        $display("PAF8_MUX_PASS checks=%0d",checks);$finish;
    end
    initial begin #1000000;$fatal(1,"MUX timeout");end
endmodule
