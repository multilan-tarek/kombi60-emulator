# MAME F²MC-16 standalone adaptation

Upstream: [mamedev/mame, src/devices/cpu/f2mc16](https://github.com/mamedev/mame/tree/master/src/devices/cpu/f2mc16).
Retrieved 2026-12-12.

CPU copyright: R. Belmont. Disassembler copyright: AJR. License: BSD-3-Clause; see [LICENSE](LICENSE).

The upstream instruction handlers retain upstream formatting and naming. Standalone changes remove MAME device lifecycle,
debugger and address-space dependencies, expose state to the wrapper, and add an instruction budget and prefix guard.
Log-only unimplemented instructions throw instead of hanging. The MB90F394H hardware reset entry is selected by the wrapper.

Additional handlers cover indirect far jumps/calls, indirect long-word transfers/addition, signed word division,
NCC flag inhibition, absolute bit loads, byte addition/decrement branches and logical operations used during startup.
RMW reads reach the memory bus with their access type. Long-word additions widen operands before computing carry;
indirect AH stores update N/Z, and their disassembly identifies `@AL, AH` correctly.
Displaced byte XOR consumes three bytes; a regression covers the input scanner's following counter reload.
Memory-indirect far calls use the appropriate three-/four-byte return address, and absolute unsigned-word
multiplication supports the application's normal display worker.
Indirect word-decrement branches implement `DWBNZ @RW0..3, rel8`, including word flags and
the documented 10/9-cycle taken/fall-through timings used by diagnostic coding reads.
Indirect byte subtraction (`SUB @RW0..3, A`) supports the Gen2 ignition-off worker.
Absolute byte NOT supports the firmware's coding-cache invalidation before its normal diagnostic reset.
Semantics are checked against the [F²MC-16LX programming manual](https://bitsavers.trailing-edge.com/components/fujitsu/f2mc-16/F2MC-16LX/CM44-00201-3E_F2MC-LX_Programming_Manual.pdf).
Cycle counts outside verified instruction cases remain estimates. The standalone wrapper supplies interrupt arbitration,
EI²OS, automatic Serial I/O 4, reload timers and packet-level CAN. Additional instruction forms are tested with synthetic fixtures;
interrupt inhibition across CCR/ILM writes and prefixes is preserved when stepping or resuming after a diagnostic stop.
This is not a claim of full instruction-set or cycle-accurate compatibility.

The maintained interrupt and timer models were cross-checked against the hardware manual and MAME's
[interrupt controller](https://github.com/mamedev/mame/blob/master/src/devices/cpu/f2mc16/f2mc16_intc.cpp) and
[reload timer](https://github.com/mamedev/mame/blob/master/src/devices/cpu/f2mc16/f2mc16_reload.cpp), copyright smf,
BSD-3-Clause. Those reference files are not included in this adaptation.

The LCD register map was also checked against MAME's
[HD66421 model](https://github.com/mamedev/mame/blob/master/src/devices/video/hd66421.cpp), copyright Tim
Schuerewegen, BSD-3-Clause. The maintained LCD model adds the observed GPIO strobes and board routing;
its buffered-read and address-wrap behaviour follows the Hitachi datasheet.
