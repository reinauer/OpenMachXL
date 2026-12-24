// lc4k_cells.v - cell library of the Verilog netlists (.vo) machfitr
// writes for the ispMACH 4000 parts with -str Verilog_sim sdf.
//
// Each cell is one element of the device: the input buffer of a pin, a
// GLB input of the switch matrix, a product term, the sum, the XOR gate
// with the output polarity, the combinatorial output, the D and T
// registers, the latch, the polarity of a control, the enable of an
// output buffer and the output buffer, and the oscillator and timer of
// the ZE parts.
//
// Every path delay of a specify block is 0 here.  Without an SDF file the
// netlist simulates the logic only; the .sdo file machfitr writes beside
// the netlist annotates each cell instance with its delays.  The time unit
// is 1 ns, the unit of the SDF file.
//
// The registers and latches carry $setuphold timing checks for the SETUP
// and HOLD entries of the SDF file.  For simulators without them, define
// FUSECRAFT_TIMING_CHECKS: the cells then check the same limits, which the
// netlist gives them as parameters, and print a line
//   FUSECRAFT_TIMING_VIOLATION <time ps> <instance> setup|hold d|t|ce <limit ps> <interval ps>
// for each violation.  A check never changes the simulated state.

`timescale 1ns/1ps

`ifdef FUSECRAFT_TIMING_CHECKS
`timescale 1ps/1ps
// Setup and hold checks of a register (the rising clock edge) or a latch
// (the falling gate edge, CLOSING_LEVEL 0).  Data is checked while ce is
// high at the edge; nothing is checked while ar or ap is active.
module lc4k_timing_checks (data, clk, ce, ar, ap);
    parameter SETUP_PS = 0, HOLD_PS = 0;
    parameter CE_SETUP_PS = 0, CE_HOLD_PS = 0;
    parameter CLOSING_LEVEL = 1'b1;
    parameter DATA_PORT = "d";
    input data, clk, ce, ar, ap;
    reg c0 = 1'bx, edge_seen = 1'b0, enabled = 1'b0;
    time data_at = 0, ce_at = 0, edge_at = 0;
    time setup_reported = -1, hold_reported = -1, ce_setup_reported = -1, ce_hold_reported = -1;
    wire quiet = ar === 1'b0 && ap === 1'b0;
    reg [8 * 256 - 1:0] scope;
    initial $sformat(scope, "%m");

    task report(input [39:0] kind, input [15:0] port, input time limit, input time interval);
        $display("FUSECRAFT_TIMING_VIOLATION\t%0d\t%0s\t%0s\t%0s\t%0d\t%0d", $time, scope, kind, port, limit, interval);
    endtask

    // Setup at the edge, from the last change before it; hold at every
    // change after it.  An interval equal to the limit meets it.
    task check;
        begin
            if (enabled && data_at <= edge_at && edge_at - data_at < SETUP_PS && setup_reported != edge_at) begin
                report("setup", DATA_PORT, SETUP_PS, edge_at - data_at);
                setup_reported = edge_at;
            end
            if (enabled && data_at > edge_at && data_at - edge_at < HOLD_PS && hold_reported != data_at) begin
                report("hold", DATA_PORT, HOLD_PS, data_at - edge_at);
                hold_reported = data_at;
            end
            if (ce_at <= edge_at && edge_at - ce_at < CE_SETUP_PS && ce_setup_reported != edge_at) begin
                report("setup", "ce", CE_SETUP_PS, edge_at - ce_at);
                ce_setup_reported = edge_at;
            end
            if (ce_at > edge_at && ce_at - edge_at < CE_HOLD_PS && ce_hold_reported != ce_at) begin
                report("hold", "ce", CE_HOLD_PS, ce_at - edge_at);
                ce_hold_reported = ce_at;
            end
        end
    endtask

    always @(data) begin
        data_at = $time;
        if (edge_seen && quiet) check;
    end
    always @(ce) begin
        ce_at = $time;
        if (edge_seen && quiet) check;
    end
    always @(ar or ap)
        if (!quiet) edge_seen = 1'b0;
    always @(clk)
        if (clk === 1'b0 || clk === 1'b1) begin
            if (c0 === !CLOSING_LEVEL && clk === CLOSING_LEVEL && quiet) begin
                edge_at = $time;
                edge_seen = 1'b1;
                // Let changes in the same time step come first.
                #0 enabled = ce === 1'b1;
                if (quiet) check;
            end
            c0 = clk;
        end
endmodule
`timescale 1ns/1ps
`endif

`celldefine

// Input buffer of a pin.  PULL is the termination of the pin when nothing
// drives it: 0 pull-up, 1 pull-down, 2 bus keeper, 3 none.
module lc4k_ibuf (pad, o);
    parameter PULL = 0;
    input pad;
    output o;
    reg held = 1'bx;
    always @(pad)
        if (pad === 1'b0 || pad === 1'b1) held = pad;
    wire level = pad !== 1'bz ? pad : PULL == 0 ? 1'b1 : PULL == 1 ? 1'b0 : PULL == 2 ? held : 1'bx;
    buf (o, level);
    specify
        (pad => o) = (0, 0);
    endspecify
endmodule

// A GLB input of the switch matrix: a pin or a macrocell output.
module lc4k_route (i, o);
    input i;
    output o;
    buf (o, i);
    specify
        (i => o) = (0, 0);
    endspecify
endmodule

// Product term: the AND of N literals; bit k of NEG complements input k.
// Its delay depends on what it drives: the sum (with its SuperWIDE steps)
// or the XOR gate, a clock or clock enable, a set or reset, an output
// enable.
module lc4k_pterm (i, o);
    parameter N = 1;
    parameter [N-1:0] NEG = {N{1'b0}};
    input [N-1:0] i;
    output o;
    assign o = &(i ^ NEG);
    specify
        (i *> o) = (0, 0);
    endspecify
endmodule

// Sum: the OR of the product terms of the macrocell.
module lc4k_sum (pt, o);
    parameter N = 1;
    input [N-1:0] pt;
    output o;
    assign o = |pt;
    specify
        (pt *> o) = (0, 0);
    endspecify
endmodule

// XOR gate of the macrocell (term 0 at b) with the output polarity.
module lc4k_xor (a, b, o);
    parameter INV = 1'b0;
    input a, b;
    output o;
    assign o = a ^ b ^ INV;
    specify
        (a => o) = (0, 0);
        (b => o) = (0, 0);
    endspecify
endmodule

// Combinatorial macrocell output, to the pin and the switch matrix.
module lc4k_comb (i, o);
    input i;
    output o;
    buf (o, i);
    specify
        (i => o) = (0, 0);
    endspecify
endmodule

// Polarity of a clock, clock enable, initialization or output enable.
module lc4k_pol (i, o);
    parameter INV = 1'b0;
    input i;
    output o;
    assign o = i ^ INV;
    specify
        (i => o) = (0, 0);
    endspecify
endmodule

// The registers and the latch: the reset (ar) wins over the set (ap);
// either one sets the state while it is high, and an unknown level makes
// the output unknown while it lasts.  INIT is the power-up state.  A clock
// edge is a change from a known low to a high level; an unknown level in
// between is skipped, and the first known level after power-up does not
// clock.

// D register: rising clock edge while ce is high.
module lc4k_dff (d, clk, ce, ar, ap, q);
    parameter INIT = 1'b0;
    parameter TIMING_CHECKS = 0;
    parameter SETUP_PS = 0, HOLD_PS = 0;
    parameter CE_SETUP_PS = 0, CE_HOLD_PS = 0;
    input d, clk, ce, ar, ap;
    output q;
    reg s, c0, qv;
    initial begin
        s = INIT;
        c0 = 1'bx;
    end
    assign q = qv;
    always @(s or ar or ap)
        qv = ar === 1'b1 ? 1'b0 : ar === 1'b0 && ap === 1'b1 ? 1'b1 : ar === 1'b0 && ap === 1'b0 ? s : 1'bx;
    always @(ar or ap)
        if (ar === 1'b1) s = 1'b0;
        else if (ap === 1'b1 && ar === 1'b0) s = 1'b1;
    always @(clk)
        if (clk === 1'b0 || clk === 1'b1) begin
            if (c0 === 1'b0 && clk === 1'b1 && ar === 1'b0 && ap === 1'b0 && ce === 1'b1)
                s <= d;
            c0 = clk;
        end
`ifdef FUSECRAFT_TIMING_CHECKS
    generate if (TIMING_CHECKS) begin : checked
        lc4k_timing_checks #(.SETUP_PS(SETUP_PS), .HOLD_PS(HOLD_PS), .CE_SETUP_PS(CE_SETUP_PS), .CE_HOLD_PS(CE_HOLD_PS),
            .CLOSING_LEVEL(1'b1), .DATA_PORT("d")) timing_checks
            (.data(d), .clk(clk), .ce(ce), .ar(ar), .ap(ap));
    end endgenerate
`endif
    specify
        (posedge clk => (q +: d)) = (0, 0);
        (ar => q) = (0, 0);
        (ap => q) = (0, 0);
        $setuphold(posedge clk, d, 0, 0);
        $setuphold(posedge clk, ce, 0, 0);
    endspecify
endmodule

// T register: toggles on the rising clock edge while t and ce are high.
module lc4k_tff (t, clk, ce, ar, ap, q);
    parameter INIT = 1'b0;
    parameter TIMING_CHECKS = 0;
    parameter SETUP_PS = 0, HOLD_PS = 0;
    parameter CE_SETUP_PS = 0, CE_HOLD_PS = 0;
    input t, clk, ce, ar, ap;
    output q;
    reg s, c0, qv;
    initial begin
        s = INIT;
        c0 = 1'bx;
    end
    assign q = qv;
    always @(s or ar or ap)
        qv = ar === 1'b1 ? 1'b0 : ar === 1'b0 && ap === 1'b1 ? 1'b1 : ar === 1'b0 && ap === 1'b0 ? s : 1'bx;
    always @(ar or ap)
        if (ar === 1'b1) s = 1'b0;
        else if (ap === 1'b1 && ar === 1'b0) s = 1'b1;
    always @(clk)
        if (clk === 1'b0 || clk === 1'b1) begin
            if (c0 === 1'b0 && clk === 1'b1 && ar === 1'b0 && ap === 1'b0 && ce === 1'b1)
                s <= t === 1'b0 ? s : t === 1'b1 ? ~s : 1'bx;
            c0 = clk;
        end
`ifdef FUSECRAFT_TIMING_CHECKS
    generate if (TIMING_CHECKS) begin : checked
        lc4k_timing_checks #(.SETUP_PS(SETUP_PS), .HOLD_PS(HOLD_PS), .CE_SETUP_PS(CE_SETUP_PS), .CE_HOLD_PS(CE_HOLD_PS),
            .CLOSING_LEVEL(1'b1), .DATA_PORT("t")) timing_checks
            (.data(t), .clk(clk), .ce(ce), .ar(ar), .ap(ap));
    end endgenerate
`endif
    specify
        (posedge clk => (q +: t)) = (0, 0);
        (ar => q) = (0, 0);
        (ap => q) = (0, 0);
        $setuphold(posedge clk, t, 0, 0);
        $setuphold(posedge clk, ce, 0, 0);
    endspecify
endmodule

// Latch: passes d while g is high and holds it while g is low.  An
// unknown level of g makes the state unknown where d differs from it,
// except before g first has a known level.
module lc4k_latch (d, g, ar, ap, q);
    parameter INIT = 1'b0;
    parameter TIMING_CHECKS = 0;
    parameter SETUP_PS = 0, HOLD_PS = 0;
    input d, g, ar, ap;
    output q;
    reg s, qv, known;
    initial begin
        s = INIT;
        known = 1'b0;
    end
    assign q = qv;
    always @(s or ar or ap)
        qv = ar === 1'b1 ? 1'b0 : ar === 1'b0 && ap === 1'b1 ? 1'b1 : ar === 1'b0 && ap === 1'b0 ? s : 1'bx;
    always @(d or g or ar or ap) begin
        if (g === 1'b0 || g === 1'b1) known = 1'b1;
        if (ar === 1'b1) s = 1'b0;
        else if (ap === 1'b1 && ar === 1'b0) s = 1'b1;
        else if (ar === 1'b0 && ap === 1'b0 && g === 1'b1) s = d;
        else if (ar === 1'b0 && ap === 1'b0 && g !== 1'b0 && known && s !== d) s = 1'bx;
    end
`ifdef FUSECRAFT_TIMING_CHECKS
    generate if (TIMING_CHECKS) begin : checked
        lc4k_timing_checks #(.SETUP_PS(SETUP_PS), .HOLD_PS(HOLD_PS),
            .CLOSING_LEVEL(1'b0), .DATA_PORT("d")) timing_checks
            (.data(d), .clk(g), .ce(1'b1), .ar(ar), .ap(ap));
    end endgenerate
`endif
    specify
        (d => q) = (0, 0);
        (posedge g => (q +: d)) = (0, 0);
        (ar => q) = (0, 0);
        (ap => q) = (0, 0);
        $setuphold(negedge g, d, 0, 0);
    endspecify
endmodule

// Enable of an output buffer: its rising edge has the enable time of the
// buffer, its falling edge the disable time.
module lc4k_oe (i, o);
    input i;
    output o;
    buf (o, i);
    specify
        (i => o) = (0, 0);
    endspecify
endmodule

// Output buffer: drives the pin while oe is high, else Z; an open-drain
// output (OD) drives only a low level.
module lc4k_obuf (i, oe, pad);
    parameter OD = 1'b0;
    input i, oe;
    output pad;
    wire level = OD ? 1'b0 : i;
    wire enable = OD ? oe & ~i : oe;
    bufif1 (pad, level, enable);
    specify
        (i => pad) = (0, 0);
        (oe => pad) = (0, 0);
    endspecify
endmodule

`endcelldefine

// The oscillator and timer of the ZE parts (OSCTIMER).  osc runs with
// PERIOD (ns; 200 is the nominal 5 MHz) while dis is low.  The timer
// counts the rising edges of osc: timer is high from DIV/2 to DIV of
// them.  res, taken in at a rising edge, holds the count at 0, so that
// the count starts one cycle after res goes low; dis stops the
// oscillator and resets the timer.  The netlist gives the output delays
// to cells of their own.
module lc4k_osctimer (dis, res, osc, timer);
    parameter DIV = 128;
    parameter real PERIOD = 200.0;
    input dis, res;
    output reg osc = 1'b0, timer = 1'b0;
    reg held = 1'b0;
    integer count = 0;
    always begin
        #(PERIOD / 2.0);
        if (dis === 1'b1) begin
            osc = 1'b0;
            timer = 1'b0;
            count = 0;
            held = 1'b0;
        end else begin
            osc = !osc;
            if (osc) begin
                count = held ? 0 : (count + 1) % DIV;
                held = res === 1'b1;
                timer = count >= DIV / 2;
            end
        end
    end
endmodule
