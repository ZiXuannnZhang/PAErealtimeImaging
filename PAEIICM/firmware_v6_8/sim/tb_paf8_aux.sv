`timescale 1ns/1ps
module tb_paf8_aux;
    reg clk=0;always #10 clk=~clk;
    reg rst_n=0,rx_valid=0;reg [7:0] rx_data=0;
    wire tx_valid;wire [7:0] tx_data,outputs;wire [2:0] state,address;wire laser,quiet;
    paf8_core dut(.clk(clk),.rst_n(rst_n),.rx_valid(rx_valid),.rx_data(rx_data),.rx_error(1'b0),
        .tx_valid(tx_valid),.tx_data(tx_data),.tx_ready(1'b1),.pulse_out(outputs),.motor_dir(),
        .state(state),.quiescent(quiet),.switch_addr(address),.laser_active(laser),.notice_event());
    reg [7:0] p[0:250],reply[0:63];integer nr=0,checks=0,elapsed=-1,daq_edges=0;
    bit monitoring=0,low_daq=0,lasers=1;
    integer origin=0,hold_ticks=3,mode=1,daq_phase=0,base,relative,expected_address;
    always @(posedge clk)begin
        if(tx_valid)begin reply[nr]=tx_data;nr=nr+1;end
        if(dut.start_fire && monitoring)elapsed=0;
        else if(elapsed>=0)elapsed=elapsed+1;
        if(dut.stop_fire)begin monitoring=0;elapsed=-1;end
        #1;
        if(monitoring && elapsed>=0)begin
            if(laser !== (lasers && elapsed<622))$fatal(1,"Alarm continuity failed at %0d",elapsed);
            if(outputs[7] !== (((elapsed>=80&&elapsed<83)||(elapsed>=336&&elapsed<339))^low_daq))
                $fatal(1,"DAQ count/polarity/timing changed at %0d",elapsed);
            if(elapsed==80||elapsed==336)daq_edges=daq_edges+1;
            base=elapsed>=336-daq_phase?336-daq_phase:80-daq_phase;relative=elapsed-base;
            expected_address=relative<origin?0:(relative-origin)/hold_ticks;
            if(expected_address>7)expected_address=0;
            if(relative<0)expected_address=0;
            if(elapsed<800)begin
                checks++;
                if(address!==expected_address[2:0])$fatal(1,"Mode %0d D=%0d H=%0d tick=%0d address=%0d expected=%0d",mode,origin,hold_ticks,elapsed,address,expected_address);
                if(dut.mux_busy !== (relative>=0 && relative<origin+8*hold_ticks))
                    $fatal(1,"Busy boundary mismatch at %0d",elapsed);
            end
        end
    end
    task check(input bit ok,input string label);
        checks++;if(!ok)$fatal(1,"%s",label);
    endtask
    task byte_in(input [7:0] b);
        @(negedge clk);rx_valid=1;rx_data=b;@(negedge clk);rx_valid=0;
    endtask
    task packet(input [7:0] cmd,input integer len,input bit bad=0);
        reg [7:0] sum;integer wait_count;
        nr=0;sum=8'h55+cmd+len;byte_in(8'h55);byte_in(cmd);byte_in(len);
        for(integer k=0;k<len;k++)begin byte_in(p[k]);sum=sum+p[k];end
        byte_in(sum^bad);wait_count=0;
        while((nr<3||nr<reply[2]+4)&&wait_count<200)begin @(negedge clk);wait_count++;end
        check(nr>=5,"response arrived");repeat(3)@(negedge clk);
    endtask
    task put32(input integer at,input [31:0] val);
        for(integer k=0;k<4;k++)p[at+k]=val>>(8*k);
    endtask
    task configure;
        for(integer k=0;k<251;k++)p[k]=0;
        p[0]=lasers?8'h99:8'h81;p[2]=low_daq?8'h80:0;put32(3,7);put32(7,1);
        for(integer k=0;k<8;k++)begin put32(11+16*k,256);put32(15+16*k,3);put32(19+16*k,80);put32(23+16*k,2);end
        for(integer k=3;k<=4;k++)begin put32(11+16*k,300);put32(23+16*k,3);end
        put32(19+16*3,5);put32(15+16*3,4);put32(19+16*4,20);put32(15+16*4,2);
        for(integer k=0;k<4;k++)begin p[143+28*k]=1;p[155+28*k]=1;end
        packet(8'h21,251);check(reply[1]==8'hA0&&address==0&&!laser,"CONFIG silent and address reset");
    endtask
    task aux(input integer settle,input integer hold,input bit bad=0);
        put32(0,7);p[4]=mode;put32(5,settle);put32(9,hold);put32(13,daq_phase);
        packet(8'h26,mode==5?17:13,bad);
    endtask
    task motion;
        for(integer k=0;k<54;k++)p[k]=0;
        put32(0,7);p[4]=255;put32(17,1);p[37]=0;put32(38,1);put32(46,800);
        packet(8'h25,54);check(reply[1]==8'hA0,"MOTION seals configuration");
    endtask
    initial begin
        repeat(5)@(negedge clk);rst_n=1;repeat(3)@(negedge clk);
        check(address==0&&!laser,"power-up outputs inactive");
        aux(1,2);check(reply[1]==8'hAF,"AUX rejected before CONFIG");
        for(integer polarity=0;polarity<2;polarity++)begin
            low_daq=polarity;lasers=1;monitoring=0;elapsed=-1;configure();
            aux(1,0);check(reply[1]==8'hAF&&!dut.mux_enable,"zero hold rejected atomically");
            aux(1,32);check(reply[1]==8'hAF,"sweep exceeding DAQ period rejected");
            aux(32'hffffffff,1);check(reply[1]==8'hAF,"slot addition overflow rejected");
            aux(1,2,1);check(reply[1]==8'hAF&&!dut.mux_enable,"corrupt AUX ignored");
            aux(1,2);check(reply[1]==8'hA0&&dut.mux_slot==3,"valid AUX accepted");
            motion();aux(0,1);check(reply[1]==8'hAF&&dut.mux_slot==3,"AUX cannot change a sealed run");
            monitoring=1;daq_edges=0;put32(0,7);packet(8'h22,4);repeat(900)@(negedge clk);
            check(state==3&&quiet&&!laser&&address==0&&daq_edges==2,"two complete sweeps and no extra DAQ; DONE resets address");
            monitoring=0;elapsed=-1;
        end
        mode=3;
        for(integer polarity=0;polarity<2;polarity++)begin
            for(integer scenario=0;scenario<5;scenario++)begin
                monitoring=0;elapsed=-1;low_daq=polarity;configure();
                aux(1,0);check(reply[1]==8'hAF&&!dut.mux_enable,"origin mode zero hold rejected");
                aux(1,32);check(reply[1]==8'hAF,"D+8H beyond period rejected");
                aux(32'hffffffff,1);check(reply[1]==8'hAF,"origin plus hold overflow rejected");
                mode=2;aux(0,1);check(reply[1]==8'hAF,"reserved mode rejected");mode=3;
                case(scenario)
                    0:begin origin=7;hold_ticks=2;end
                    1:begin origin=0;hold_ticks=1;end
                    2:begin origin=1;hold_ticks=1;end
                    3:begin origin=248;hold_ticks=1;end
                    4:begin origin=8;hold_ticks=31;end
                endcase
                aux(origin,hold_ticks);
                check(reply[1]==8'hA0&&dut.mux_first==origin+hold_ticks&&dut.mux_slot==hold_ticks,"one-time origin accepted");
                motion();aux(0,1);check(reply[1]==8'hAF&&dut.mux_first==origin+hold_ticks,"sealed origin cannot change");
                monitoring=1;daq_edges=0;put32(0,7);packet(8'h22,4);repeat(900)@(negedge clk);
                check(state==3&&quiet&&address==0&&daq_edges==2,"origin run complete with unchanged DAQ count");
            end
        end
        for(integer polarity=0;polarity<2;polarity++)begin
            mode=5;daq_phase=81;origin=7;hold_ticks=2;
            monitoring=0;elapsed=-1;low_daq=polarity;configure();
            aux(origin,hold_ticks);check(reply[1]==8'hAF&&!dut.mux_enable,"invalid phase cannot underflow the reference");
            daq_phase=70;aux(origin,hold_ticks);
            check(reply[1]==8'hA0&&dut.mux_reference_delay==10,"laser-period lead accepted before MOTION");
            motion();monitoring=1;daq_edges=0;put32(0,7);packet(8'h22,4);repeat(900)@(negedge clk);
            check(state==3&&quiet&&address==0&&daq_edges==2,"laser-aligned sweeps run before unchanged DAQ triggers");
        end
        // STOP also clears the advanced reference before it can trigger a new sweep.
        origin=1;hold_ticks=2;
        lasers=0;configure();aux(1,2);motion();monitoring=1;put32(0,7);packet(8'h22,4);
        repeat(80)@(negedge clk);packet(8'h23,0);check(!laser&&address==0&&quiet,"STOP during sweep clears pins immediately");
        lasers=1;monitoring=0;elapsed=-1;configure();aux(1,2);motion();put32(0,7);packet(8'h22,4);
        check(laser,"laser warning covers initial delay and pulse gaps");packet(8'h23,0);check(!laser&&address==0,"STOP clears alarm");
        configure();check(!dut.mux_enable,"new CONFIG clears stale AUX");
        aux(0,1);check(reply[1]==8'hA0&&dut.mux_slot==1,"minimum one-clock slot accepted");
        rst_n=0;#1;check(!laser&&address==0,"async reset clears alarm and selector");
        $display("PAF8_AUX_PASS checks=%0d; every selector tick and DAQ edge checked",checks);$finish;
    end
    initial begin #1000000;$fatal(1,"AUX timeout");end
endmodule
