#ifndef CLUSTER_EMU_API_H
#define CLUSTER_EMU_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct EmuHandle EmuHandle;

uint32_t emu_api_version(void);

EmuHandle *emu_create(uint32_t profile_index);

void emu_destroy(EmuHandle *handle);

const char *emu_error(const EmuHandle *handle);

int emu_load(EmuHandle *handle, const char *path);

/* A null path disconnects the optional 1024-byte EEPROM. Loads a read-only working copy and resets the CPU. */
int emu_eeprom_load(EmuHandle *handle, const char *path);

/* Permit SPI writes to the working copy; creates an erased image if absent. Original files are never written.
   enabled must be 0/1. Neither call executes the CPU; incremental registers remain unsupported. */
int emu_eeprom_writable(EmuHandle *handle, uint32_t enabled);

/* Copy exactly 1024 current working bytes, or fail when disconnected. No bus access or CPU execution. */
int emu_eeprom_copy(const EmuHandle *handle, uint8_t *bytes, size_t count);

/* loaded, read bytes, unsupported commands, blocked writes; optional fifth value: writable.
   At least four entries are required. Does not access the emulated bus or execute the CPU. */
int emu_eeprom_state(const EmuHandle *handle, uint64_t *values, size_t count);

int emu_reset(EmuHandle *handle);

int emu_run(EmuHandle *handle, uint32_t instructions, int exploratory_io);

int emu_state(const EmuHandle *handle, uint64_t *values, size_t count);

int emu_read_memory(const EmuHandle *handle, uint32_t address, uint8_t *bytes, size_t count);

/* unit 0/1; flags bit 0 = extended, bit 1 = remote; length 0..8. Does not execute or reset the CPU.
   result[0] = CanStatus (received/filtered/halted/transmitted/overrun = 0..4), result[1] = buffer or 255. */
int emu_can_receive(EmuHandle *handle, uint32_t unit, uint32_t identifier, uint32_t flags, const uint8_t *data,
                    size_t length, uint32_t *result, size_t capacity);

/* Newest first; 14 uint64_t values per record: cycles, ID, DLC, flags, status, buffer, eight data bytes.
   capacity counts uint64_t elements. Returns the number of complete records copied. */
size_t emu_can_events(const EmuHandle *handle, uint32_t unit, uint64_t *values, size_t capacity);

uint64_t emu_can_event_count(const EmuHandle *handle, uint32_t unit);

/* Chronological events after sequence "after"; 15 uint64_t values per record:
   sequence followed by the 14 emu_can_events fields. metadata[0..2] = last copied sequence,
   discarded events before that sequence, reset detected (after > current count).
   A zero-capacity/null-values query returns the current event count without consuming events. */
size_t emu_can_events_since(const EmuHandle *handle, uint32_t unit, uint64_t after, uint64_t *values, size_t capacity,
                            uint64_t *metadata, size_t count);

/* One optional repeated raw RX frame per controller. Interval is 1000..1e12 emulated CPU cycles.
   First arrival is due on the next CPU advance; neither this call nor debugger reads execute the CPU. */
int emu_can_repeat(EmuHandle *handle, uint32_t unit, uint32_t identifier, uint32_t flags, const uint8_t *data,
                   size_t length, uint64_t interval);

int emu_can_repeat_stop(EmuHandle *handle, uint32_t unit);

/* enabled,ID,DLC,flags,interval,next cycle,emitted,skipped, followed by eight data bytes. */
int emu_can_repeat_state(const EmuHandle *handle, uint32_t unit, uint64_t *values, size_t count);

/* Sixteen independent sources per controller; source 0..15. flags: extended=1, remote=2,
   stop after accepted RX=4. Payload edits preserve existing periodic deadlines.
   delay is the first arrival offset for a new/re-enabled source, in CPU cycles. */
int emu_can_source(EmuHandle *handle, uint32_t unit, uint32_t source, uint32_t identifier, uint32_t flags,
                   const uint8_t *data, size_t length, uint64_t interval, uint64_t delay);

int emu_can_source_stop(EmuHandle *handle, uint32_t unit, uint32_t source);

/* Two optional rolling fields per source; low contiguous mask up to FFFF, little endian.
   step is added once per actual emission modulo modulus; other payload bits are retained. */
int emu_can_source_counter(EmuHandle *handle, uint32_t unit, uint32_t source, uint32_t counter, uint32_t offset,
                           uint32_t mask, uint32_t step, uint32_t modulus);

/* Adds numerator/denominator per emission, retaining fractional pulses across numerator edits.
   denominator must be nonzero; the increment must be smaller than modulus. */
int emu_can_source_counter_fraction(EmuHandle *handle, uint32_t unit, uint32_t source, uint32_t counter,
                                    uint32_t offset, uint32_t mask, uint32_t numerator, uint32_t denominator,
                                    uint32_t modulus);

/* Same sixteen fields as emu_can_repeat_state, then accepted count and last RX status. */
int emu_can_source_state(const EmuHandle *handle, uint32_t unit, uint32_t source, uint64_t *values, size_t count);

/* Firmware raster: 394H=128x155, 395H=130x155 luminance bytes (0 dark, 255 lit).
   values: width,height,index writes,data writes,RD strobes,display-enable mask,generation.
   Query dimensions with pixels=nullptr, capacity=0. No CPU or bus side effects. */
int emu_lcd_frame(const EmuHandle *handle, uint8_t *pixels, size_t capacity, uint64_t *values, size_t count);

/* unit 0/1; R0..R17, X counter,Y counter,read latch,bus output,scan duty,GRAM-written flag.
   394H: 24 uint64_t values required. 395H: unit0 only, 38 values: R0..R1F then the same six
   counter/status fields (scan height=160). Side-effect-free snapshots. */
int emu_lcd_controller_state(const EmuHandle *handle, uint32_t unit, uint64_t *values, size_t count);

/* P3.1 (394H) or P3.7 (395H) data / P3.2 rising clock / P3.3 latch capture, without a physical chain-width assumption.
 * Last frame data (last 64 bits), bit count, known flag; pending data and bit count;
 * clock and latch edge counts; last frame PC and cycles. Requires 9 uint64 values. */
int emu_serial_output_state(const EmuHandle *handle, uint64_t *values, size_t count);

/* Button 0=IKE, 1=BC, 2=CHECK; pressed 0/1. Sets external input without executing the CPU. */
int emu_button(EmuHandle *handle, uint32_t button, uint32_t pressed);

/* IKE/BC/CHECK held flags, CAN source active, next deadline, emitted and coalesced frames. 7 uint64 values. */
int emu_button_state(const EmuHandle *handle, uint64_t *values, size_t count);

int emu_adc_input(EmuHandle *handle, uint32_t channel, uint32_t value);

/* conversions,ADCS,ADCR,ADER, followed by fifteen external raw input values. Does not advance conversion. */
int emu_adc_state(const EmuHandle *handle, uint64_t *values, size_t count);

/* Pair 0..5; 21 values: control0,control1,clock,PRL0 word,PRL1 word;
   two records of enabled,running,high,counter,low ticks,high ticks,clock divider;
   underflows0,underflows1. Divider zero denotes cascaded or unsupported clock. No bus side effects. */
int emu_ppg_state(const EmuHandle *handle, uint32_t pair, uint64_t *values, size_t count);

uint32_t emu_disassemble(EmuHandle *handle, uint32_t address, char *text, size_t capacity);

size_t emu_source_size(const EmuHandle *handle, uint32_t source);

int emu_bitmap(EmuHandle *handle, uint32_t source, uint32_t offset, uint32_t width, uint32_t height, uint32_t stride,
               uint32_t layout, uint32_t flags, uint32_t bits_per_pixel, uint8_t *pixels, size_t capacity,
               uint64_t *missing_bytes);

size_t emu_assets(const EmuHandle *handle, uint32_t *values, size_t capacity);

size_t emu_events(const EmuHandle *handle, uint32_t *values, size_t capacity);

size_t emu_profile_count(void);

const char *emu_profile_chip(size_t index);

int emu_profile_supported(size_t index);

#ifdef __cplusplus
}
#endif

#endif // CLUSTER_EMU_API_H
