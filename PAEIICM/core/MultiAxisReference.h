#if 0
// v1-baseline (bf63d8d), reference only.
// src/fpga_control.h: motorOrder[3] maps fast/middle/slow to physical axes 0..2.
// src/fpga_motion.h: motorCycles[3], steps per group and low group gaps.
// src/fpga_sync.inl: axis windows repeat inner_count with inner_gap,
// then outer_count with outer_gap. Middle/slow advanceSteps follow fast groups.
// src/fpga_final_return.inl: finalReturnMask selects physical axes,
// return_axis, delay, count, repeats, gap and window describe the return segment.
#endif
