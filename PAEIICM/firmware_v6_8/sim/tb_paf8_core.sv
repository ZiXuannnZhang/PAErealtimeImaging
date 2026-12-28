`timescale 1ns/1ps
module tb_paf8_core;
    reg clk=0; always #10 clk=~clk;
    reg rst_n=0, rx_valid=0, rx_error=0;
    reg [7:0] rx_data=0;
    wire tx_valid; wire [7:0] tx_data;
    wire [7:0] outputs; wire [2:0] dirs,state; wire quiet,buzzer_alert_only;
    integer cycle=0;
    wire tx_ready=(cycle%5!=0); // Exercise response backpressure.
    paf8_core #(.FRAME_TIMEOUT(100)) dut(
        .clk(clk),.rst_n(rst_n),.rx_valid(rx_valid),.rx_data(rx_data),.rx_error(rx_error),
        .tx_valid(tx_valid),.tx_data(tx_data),.tx_ready(tx_ready),.pulse_out(outputs),
        .motor_dir(dirs),.state(state),.quiescent(quiet),.buzzer_alert_only(buzzer_alert_only));
    reg [7:0] p[0:254], reply[0:255];
    integer rlen=0, checks=0, start_cycle=0, k;
    integer notices[0:5];
    initial for(integer i=0;i<6;i=i+1) notices[i]=0;
    integer daq_end=0, done_before;
    wire offsets_done;
    tb_stop_offsets offsets(offsets_done);
    integer ready_before,start_before,stop_before;
    always @(posedge clk)begin
        #2;if(rst_n && dut.notice_event!=0)notices[dut.notice_event]=notices[dut.notice_event]+1;
    end
    bit model_running=0;
    reg [7:0] model_enable=0, model_low=0;
    reg [31:0] model_period[0:7],model_width[0:7],model_count[0:7];
    reg [63:0] model_delay[0:7];
    longint unsigned elapsed, relative;
    bit expected;
    always @(posedge clk) begin
        cycle=cycle+1;
        if(tx_valid && tx_ready) begin reply[rlen]=tx_data; rlen=rlen+1; end
        if(!rst_n) begin model_running=0; model_low=0; daq_end=0; end
        else begin
            if(dut.config_fire) model_low=dut.payload[2];
            if(dut.start_fire) begin
                model_running=1; start_cycle=cycle; model_enable=dut.enable_mask;
                for(integer z=0;z<8;z=z+1) begin
                    model_period[z]=dut.period[z]; model_width[z]=dut.width[z];
                    model_delay[z]=dut.delay[z]; model_count[z]=dut.count[z];
                end
            end
            if(dut.stop_fire) model_running=0;
        end
        #1;
        for(integer z=0;z<8;z=z+1) begin
            expected=0; elapsed=cycle-start_cycle;
            if(model_running && model_enable[z] && elapsed>=model_delay[z]) begin
                relative=elapsed-model_delay[z];
                expected=(relative%model_period[z]<model_width[z]) &&
                         (model_count[z]==0 || relative/model_period[z]<model_count[z]);
            end
            if(z==7) begin
                if(expected && relative%model_period[z]==0) daq_end=cycle+model_width[z];
                if(!model_running && cycle<daq_end) expected=1;
            end
            if(outputs[z] !== (expected ^ model_low[z]))
                $fatal(1,"Wave mismatch channel %0d cycle %0d elapsed %0d",z,cycle,elapsed);
        end
    end
    task automatic check(input bit ok,input string name);
        checks=checks+1;
        if(!ok) $fatal(1,"Check failed: %s",name);
    endtask
    task automatic byte_in(input reg [7:0] b);
        @(negedge clk); rx_data=b; rx_valid=1;
        @(negedge clk); rx_valid=0;
    endtask
    task automatic send_packet(input reg [7:0] cmd,input integer len,input bit bad_sum=0);
        reg [7:0] sum;
        if(cmd==8'h21 && len==139) begin
            for(integer q=139;q<251;q=q+1)p[q]=0;
            for(integer q=0;q<4;q=q+1)begin p[143+28*q]=1;p[155+28*q]=1;end
            len=251;
        end
        rlen=0; sum=8'h55+cmd+len;
        byte_in(8'h55); byte_in(cmd); byte_in(len);
        for(integer q=0;q<len;q=q+1) begin byte_in(p[q]); sum=sum+p[q]; end
        byte_in(sum ^ (bad_sum ? 8'h01:8'h00));
    endtask
    task automatic await_reply(input reg [7:0] cmd,input integer size);
        integer timeout; reg [7:0] sum;
        timeout=0;
        while(rlen<size && timeout<300) begin @(negedge clk); timeout=timeout+1; end
        if(rlen!=size) $display("DIAG checks=%0d command=%02x len=%0d rlen=%0d expected=%0d response=%02x state=%0d parser=%0d busy=%0d build=%0d",checks,dut.command,dut.length,rlen,size,reply[1],state,dut.parser,dut.response_busy,dut.response_build);
        check(rlen==size,"reply size/timeout");
        check(reply[0]==8'h55 && reply[1]==cmd && reply[2]==size-4,"reply header");
        sum=0; for(integer q=0;q<size-1;q=q+1) sum=sum+reply[q];
        check(sum==reply[size-1],"reply checksum");
        repeat(3) @(negedge clk);
    endtask
    task automatic put32(input integer offset,input reg [31:0] value);
        for(integer q=0;q<4;q=q+1) p[offset+q]=value>>(8*q);
    endtask
    function automatic [31:0] get_reply32(input integer offset);
        return {reply[offset+3],reply[offset+2],reply[offset+1],reply[offset]};
    endfunction
    task automatic configure(input bit continuous=0);
        for(integer q=0;q<255;q=q+1) p[q]=0;
        p[0]=8'hff; p[1]=5; p[2]=8'haa; put32(3,32'h12345678); put32(7,1);
        for(integer q=0;q<8;q=q+1) begin
            put32(11+16*q,10+q*2); put32(15+16*q,1+q);
            put32(19+16*q,q+2); put32(23+16*q,continuous?0:3+q);
        end
        put32(11+16*4,16); put32(23+16*4,continuous?0:6);
        put32(11+16*6,20); put32(23+16*6,continuous?0:8);
    endtask
    task automatic start_run;
        ready_before=notices[1];start_before=notices[2];
        for(integer q=0;q<46;q=q+1)p[q]=0;
        put32(0,32'h12345678);p[4]=255;p[37]=0;put32(17,1);put32(38,1);
        send_packet(8'h25,46);await_reply(8'hA0,5);
        check(notices[1]==ready_before+1,"complete CONFIG/MOTION confirms once");
        send_packet(8'h25,46);await_reply(8'hA0,5);
        check(notices[1]==ready_before+1,"MOTION retry does not repeat confirmation");
        put32(0,32'h12345678); send_packet(8'h22,4); await_reply(8'hA0,5);
        check(reply[3]==8'h22,"START ACK");
        check(notices[2]==start_before+1,"accepted START notice");
    endtask
    task automatic stop_run;
        send_packet(8'h23,0); await_reply(8'hA0,5);
        check(state==0 && quiet && outputs==model_low,"STOP confirmed idle");
    endtask
    bit monitor_idle=0;
    always @(negedge clk) if(monitor_idle && (outputs[2:0]!==0 || dirs!==0))
        $fatal(1,"Unexpected STEP or DIR");

    task automatic arm68(input reg [7:0] mask,input bit forever_run,input bit high_word);
        configure(forever_run);
        p[0]=mask; p[1]=0; p[2]=0;
        put32(19,64); put32(131,64);
        for(integer j=139;j<251;j=j+1)p[j]=0;
        for(integer j=0;j<4;j=j+1)begin p[143+28*j]=1;p[155+28*j]=1;end
        p[139]=high_word; p[223]=high_word;
        send_packet(8'h21,251); await_reply(8'hA0,5);
        for(integer j=0;j<78;j=j+1)p[j]=0;
        put32(0,32'h12345678); p[4]=255; p[37]=255; put32(46,128);
        for(integer j=54;j<78;j=j+4)put32(j,1);
    endtask

    task automatic reject68(input reg [7:0] mask,input integer size,input reg [7:0] ret_axis);
        arm68(mask,0,0); p[4]=ret_axis;
        send_packet(8'h25,size); await_reply(8'hAF,6);
        send_packet(8'h22,4); await_reply(8'hAF,6);
        check(state==1 && quiet && !dut.motion_ready,"invalid motion cannot arm");
        stop_run();
    endtask

    task automatic run68;
        send_packet(8'h25,54); await_reply(8'hA0,5);
        send_packet(8'h22,4); await_reply(8'hA0,5);
    endtask

    initial begin
        repeat(5) @(negedge clk); rst_n=1; repeat(5) @(negedge clk);
        check(state==0 && quiet && outputs==0 && dirs==0,"reset idle");
        check(dut.notice_event==0,"reset is silent");
        send_packet(8'h20,0); await_reply(8'hB8,18);
        check({reply[6],reply[5],reply[4],reply[3]}==32'h38464150,"PAF8 signature");
        check(get_reply32(9)==50000000 && reply[13]==1 && reply[7]==6 && reply[8]==8 && reply[16]==255,"v6.8 laser-clock capabilities");
        check(notices[1]==0 && notices[2]==0 && notices[5]==0,"capability queries are silent");
        put32(0,32'h12345678); send_packet(8'h22,4); await_reply(8'hAF,6);
        check(state==0,"unarmed START rejected");
        check(notices[5]==1 && notices[2]==0,"rejected START sounds error, not success");
        check(!buzzer_alert_only,"reset buzzer mode");
        p[0]=0;send_packet(8'h27,1);await_reply(8'hA0,5);
        check(reply[3]==8'h27 && !buzzer_alert_only,"mode zero");
        p[0]=1;send_packet(8'h27,1);await_reply(8'hA0,5);
        check(reply[3]==8'h27 && buzzer_alert_only,"mode one");
        p[0]=0;p[1]=0;
        send_packet(8'h27,0);await_reply(8'hAF,6);
        check(reply[3]==8'h27 && reply[4]==2 && buzzer_alert_only,"empty mode");
        send_packet(8'h27,2);await_reply(8'hAF,6);
        check(reply[3]==8'h27 && reply[4]==2 && buzzer_alert_only,"long mode");
        p[0]=2;send_packet(8'h27,1);await_reply(8'hAF,6);
        check(reply[3]==8'h27 && reply[4]==5 && buzzer_alert_only,"invalid mode");
        configure(); send_packet(8'h21,139,1); await_reply(8'hAF,6);
        check(state==0 && dirs==0 && outputs==0,"checksum leaves config unchanged");
        send_packet(8'h21,138); await_reply(8'hAF,6);
        send_packet(8'h21,255); await_reply(8'hAF,6);
        check(state==0,"wrong and oversized lengths rejected");
        configure(); put32(15,10); send_packet(8'h21,139); await_reply(8'hAF,6);
        configure(); put32(7,10); send_packet(8'h21,139); await_reply(8'hAF,6);
        configure(); p[0]=8'h10; send_packet(8'h21,139); await_reply(8'hAF,6);
        configure(); put32(11+16*4,1); send_packet(8'h21,139); await_reply(8'hAF,6);
        configure(); put32(3,0); send_packet(8'h21,139); await_reply(8'hAF,6);
        configure(); p[1]=8; send_packet(8'h21,139); await_reply(8'hAF,6);
        configure(); p[0]=0; send_packet(8'h21,139); await_reply(8'hAF,6);
        check(state==0 && outputs==0,"invalid config never partially applies");
        configure(); send_packet(8'h21,139); await_reply(8'hA0,5);
        check(state==1 && quiet && dirs==5 && outputs==8'haa,"CONFIG only arms");
        check(buzzer_alert_only,"CONFIG preserves mode");
        check(notices[1]==0,"CONFIG without MOTION never sounds ready");
        put32(0,32'h12345679); send_packet(8'h22,4); await_reply(8'hAF,6);
        check(state==1,"run ID mismatch rejected"); start_run();
        repeat(400) @(negedge clk);
        send_packet(8'h24,0); await_reply(8'hB9,43);
        check(reply[3]==3 && reply[5]==1 && get_reply32(6)==32'h12345678,"finite done and run ID");
        check(notices[3]==1,"natural DONE notice exactly once");
        check(!dut.laser_active,"finished laser task clears reminder condition");
        for(k=0;k<8;k=k+1) check(get_reply32(10+4*k)==((k==4)?6:(k==6)?8:3+k),"emitted finite counts");
        stop_before=notices[4];stop_run(); stop_run();
        check(notices[4]==stop_before,"cleanup STOP after DONE is silent");
        put32(0,32'h12345678); send_packet(8'h22,4); await_reply(8'hAF,6);
        check(state==0,"STOP cancels armed configuration");
        configure(1); send_packet(8'h21,139); await_reply(8'hA0,5); start_run();
        put32(0,32'h12345678); send_packet(8'h22,4); await_reply(8'hAF,6);
        configure(); send_packet(8'h21,139); await_reply(8'hAF,6);
        check(state==2 && !quiet,"continuous running rejects repeated START and CONFIG");
        check(dut.laser_active,"laser reminder remains active between pulses");
        send_packet(8'h23,1); await_reply(8'hAF,6); check(state==2,"malformed STOP cannot act");
        send_packet(8'hff,0); await_reply(8'hAF,6); check(state==2,"unknown command cannot act");
        stop_before=notices[4];stop_run();
        check(buzzer_alert_only,"STOP preserves mode");
        check(notices[4]==stop_before+1,"STOP while running has its own notice");
        check(!dut.laser_active,"STOP immediately clears laser reminder");
        // Truncated packet and UART framing error recover without applying data.
        rlen=0; byte_in(8'h55); byte_in(8'h21); byte_in(139); byte_in(8'hff);
        repeat(110) @(negedge clk); await_reply(8'hAF,6);
        send_packet(8'h20,0); await_reply(8'hB8,18);
        rlen=0; byte_in(8'h55); byte_in(8'h21);
        @(negedge clk); rx_error=1; @(negedge clk); rx_error=0; await_reply(8'hAF,6);
        check(state==0,"framing errors cannot arm outputs");
        // Near uint32 limits must not wrap into short delays or periods.
        configure(); p[0]=1; put32(11,32'hffffffff); put32(15,1);
        put32(19,32'hffffffff); put32(23,32'hffffffff);
        send_packet(8'h21,139); await_reply(8'hA0,5); start_run();
        repeat(100) @(negedge clk); check(dut.emitted[0]==0 && state==2,"max delay remains pending");
        check(!dut.laser_active,"motor-only run does not warn about laser");stop_run();
        configure(); p[0]=1; put32(11,32'hffffffff); put32(15,1); put32(19,1); put32(23,32'hffffffff);
        send_packet(8'h21,139); await_reply(8'hA0,5); start_run();
        repeat(100) @(negedge clk); check(dut.emitted[0]==1 && state==2,"max period remains pending"); stop_run();
        // Actual 50 MHz timing: Clock 200 Hz, Q 100 Hz, delayed 100 us.
        // The per-tick oracle checks all edges, widths and independent termination.
        configure();p[0]=8'h19;p[2]=0;
        put32(11+16*3,250000);put32(15+16*3,500);put32(19+16*3,0);put32(23+16*3,4);
        put32(11+16*4,500000);put32(15+16*4,500);put32(19+16*4,5000);put32(23+16*4,2);
        send_packet(8'h21,139);await_reply(8'hA0,5);start_run();
        repeat(800000) @(negedge clk);
        check(state==3&&quiet&&dut.emitted[3]==4&&dut.emitted[4]==2,"200 Hz Clock / 100 Hz Q finite counts");
        check(!dut.laser_active,"independent Q final completion clears laser alarm");stop_run();
        // Deterministic pseudo-random configurations, now with unequal Q periods/counts.

        for(integer trial=0;trial<20;trial=trial+1) begin
            configure(); p[2]=$random; p[1]=trial%8;
            for(k=0;k<8;k=k+1) begin
                put32(11+16*k,2+((trial*17+k*11)%47));
                put32(15+16*k,1+((trial+k)%(1+((trial*17+k*11)%47))));
                put32(19+16*k,1+(trial*3+k)%31); put32(23+16*k,1+(trial+k)%7);
            end
            put32(15+16*4,1); put32(15+16*6,1);
            send_packet(8'h21,139); await_reply(8'hA0,5); start_run();
            repeat(500) @(negedge clk); check(state==3 && quiet,"random finite completion"); stop_run();
        end
        configure(1); send_packet(8'h21,139); await_reply(8'hA0,5); start_run();
        // STOP is actionable during reply transmission; retry supplies ACK.
        send_packet(8'h24,0); repeat(8) @(negedge clk); send_packet(8'h23,0);
        repeat(100) @(negedge clk); check(state==0 && quiet,"pipelined STOP acts during response"); stop_run();
        configure(1); send_packet(8'h21,139); await_reply(8'hA0,5); start_run();
        @(negedge clk); rst_n=0; repeat(3) @(negedge clk); rst_n=1;
        repeat(10) @(negedge clk); check(outputs==0 && dirs==0 && state==0,"reset interrupts running outputs");
        monitor_idle=1;
        reject68(8'h19,54,255); reject68(8'h1a,54,255); reject68(8'h1c,54,255);
        reject68(8'h18,46,255); reject68(8'h18,62,255); reject68(8'h18,78,255);
        reject68(8'h18,54,1);
        arm68(8'h18,0,0); run68();
        while(cycle-start_cycle<128) @(negedge clk);
        check(state==2 && dut.emitted[3]==6 && dut.emitted[4]==6,"finite deadline");
        @(negedge clk); check(state==3 && quiet,"DONE after completion counter"); stop_run();
        arm68(8'h18,1,0); run68(); repeat(180) @(negedge clk);
        check(state==2 && dut.emitted[4]>6,"continuous past deadline"); stop_run();
        monitor_idle=0;
        // The oracle above checks every edge. Put the low word at 64 so
        // the real borrow occurs after only 64 ticks, without forcing DUT state.
        for(integer hi=0;hi<2;hi=hi+1)begin
            arm68(8'h99,1,hi!=0); p[37]=0; put32(38,1);
            check(dut.delay[0]=={hi[31:0],32'd64} && dut.delay[7]==dut.delay[0],"delay load");
            run68();
            while(cycle-start_cycle<63) @(negedge clk);
            check(!outputs[0] && !outputs[7] && dut.emitted[4]>0,"warmup");
            if(hi!=0)
                check(dut.channels[0].engine.ticks==64'h100000000 &&
                      dut.channels[7].engine.ticks==64'h100000000,"before borrow");
            @(negedge clk);
            if(hi==0) check(outputs[0] && outputs[7],"first STEP and DAQ");
            else begin
                check(dut.channels[0].engine.ticks==64'hffffffff &&
                      dut.channels[7].engine.ticks==64'hffffffff &&
                      dut.emitted[0]==0 && dut.emitted[7]==0,"borrow without edge");
            end
            stop_run();
        end
        // Make CONFIG visible exactly on the last asserted or first idle edge.
        for(integer after_end=0;after_end<2;after_end=after_end+1) begin
            configure(1); p[2]=after_end ? 0 : 8'haa;
            put32(123,2500);put32(127,1600);put32(131,0);
            send_packet(8'h21,139);await_reply(8'hA0,5);start_run();
            done_before=notices[3];
            send_packet(8'h23,0);await_reply(8'hA0,5);
            check(state==0 && !quiet && !dut.laser_active && !dut.mux_busy &&
                  outputs[6:0]==model_low[6:0] && outputs[7]!=model_low[7],"only DAQ drains");
            send_packet(8'h23,0);await_reply(8'hA0,5);
            send_packet(8'h24,0);await_reply(8'hB9,43);
            check(reply[3]==0 && reply[5]==0 && get_reply32(38)==1,"busy IDLE status");
            configure();
            while(cycle<daq_end-511+after_end) @(negedge clk);
            send_packet(8'h21,139);
            check(cycle==daq_end-1+after_end && quiet==after_end,"CONFIG sampling edge");
            if(!after_end) begin
                await_reply(8'hAF,6);
                check(reply[4]==4 && state==0 && quiet && outputs==model_low,"last tick rejects CONFIG");
            end else begin
                await_reply(8'hA0,5);
                check(state==1 && quiet,"first idle accepts CONFIG");
            end
            check(notices[3]==done_before && dut.emitted[7]==1,"no DONE or extra DAQ edge");
            stop_run();
        end
        $display("B02 PASS polarity, immediate non-DAQ stop, busy STATUS, CONFIG last/next, no DONE");
        wait(offsets_done);
        $display("PAF8_CORE_PASS checks=%0d cycles=%0d",checks,cycle); $finish;
    end
    initial begin #100000000; $fatal(1,"Core simulation timeout"); end
endmodule

// B01. At every offset fork the real uninterrupted HIGH state into a STOP
// probe. Compare its successor to the real draining lane. This checks every
// possible entry into the same countdown in linear rather than quadratic time.
module tb_stop_offsets(output reg done);
    reg clk=0, rst_n=0, start=0, stop=0, hard_stop=0;
    reg [31:0] width;
    wire wave, busy, rising, probe_wave, probe_busy, probe_rise, motor;
    wire [31:0] emitted, probe_count;
    `define PORTS .clk(clk),.rst_n(rst_n),.start(start),.hard_stop(hard_stop),.enable(1'b1), \
        .period_ticks(width+32'd3),.width_ticks(width),.pulse_count(32'd0),.delay_ticks(64'd0), \
        .inner_gap(64'd0),.outer_gap(64'd0),.inner_count(32'd1),.outer_count(32'd1), \
        .group_size(32'd0),.group_gap(32'd0)
    paf8_channel #(.FINISH_PULSE_ON_STOP(1)) draining(`PORTS,.stop(stop),
        .asserted(wave),.busy(busy),.rising(rising),.emitted(emitted));
    paf8_channel #(.FINISH_PULSE_ON_STOP(1)) probe(`PORTS,.stop(1'b1),
        .asserted(probe_wave),.busy(probe_busy),.rising(probe_rise),.emitted(probe_count));
    paf8_channel legacy(`PORTS,.stop(stop),.asserted(motor));
    `undef PORTS
    task automatic tick;
        #1;clk=1;#1;clk=0;
    endtask
    task automatic sweep(input integer w);
        width=w;rst_n=0;start=0;stop=0;tick();
        rst_n=1;start=1;stop=1;tick();
        if(wave || busy || emitted || rising || probe_rise || motor) $fatal(1,"STOP on edge");
        stop=0;tick();start=0;
        if(!wave || !motor || emitted!=1) $fatal(1,"missing first edge");
        for(integer t=1;t<=w+4;t=t+1) begin
            stop=(t==1 || t==3 || t==w/2);
            if(t<=w) begin
                probe.phase=3'd2;probe.ticks=w-t;probe.asserted=1;probe.emitted=1;
            end
            tick();
            if(wave!==(t<w) || busy!==(t<w) || emitted!=1 || motor || rising ||
               probe_wave!==wave || probe_busy!==busy || probe_count!=1 || probe_rise ||
               (wave && (probe.ticks!=w-1-t || draining.ticks!=probe.ticks || probe.phase!=4)))
                $fatal(1,"STOP width=%0d offset=%0d",w,t);
        end
        $display("B01 width=%0d STOP offsets 0..%0d PASS",w,w+1);
    endtask
    initial begin
        done=0;
        sweep(1);sweep(2);sweep(500);sweep(1000);sweep(500000);
        start=1;stop=0;tick();start=0;stop=1;tick();hard_stop=1;tick();
        if(busy || wave) $fatal(1,"hard stop");
        hard_stop=0;stop=0;start=1;tick();start=0;stop=1;tick();rst_n=0;#1;
        if(busy || wave || emitted) $fatal(1,"async reset");
        $display("B01 repeated STOP, hard stop, async reset PASS");
        done=1;
    end
endmodule
