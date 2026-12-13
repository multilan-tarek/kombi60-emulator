# Cluster emulator instructions

These rules apply to maintained code, tests and documentation. The core uses C++20 and the desktop uses Python 3.10+ with PySide6. Both support macOS and Linux.

## Scope and dependencies

- Inspect the implementation and preserve unrelated changes. Apply formatting to maintained code only; preserve vendored MAME code, licences and interfaces.
- Keep CPU, memory, hardware profiles and display decoding independent of the GUI and operating system. Use CMake for the core.
- Exclude generated builds, environments, captures, private firmware and EEPROM images from version control. Preserve supplied source images during tests.
- Keep hardware observations, model assumptions and presentation approximations distinct. Support claims require the corresponding original firmware or hardware evidence.
- Keep application instructions neutral: state the required behaviour, its technical constraint and a useful verification. Omit attributed requests, complaint narratives and development history.
- Keep the local project free of GitHub Actions and CI scaffolding.
- Add only features within the current task. External adapter controls, diagnostic dashboards and unsolicited dependencies do not belong in the desktop.

- Keep firmware builders, patch configuration, custom graphics, generated coding packages and firmware-specific tests in the sibling `kombi60-modded-firmware` project. The emulator owns CPU/peripheral execution, desktop controls and coding transport. Firmware integration tests may use `CLUSTER_MODDED_FIRMWARE_DIR`; building the emulator must not require the firmware project.
- Load generated BINs directly from the firmware project's `output/` directory. Do not retain compatibility symlinks in the emulator; keep its working EEPROM files independent.
- Keep the extension coding wire layout compatible with the independent codec in `kombi60-modded-firmware/tools/gen2_pages/custom_coding.py`.

## Hardware profiles

- M90F394H/Gen1 and M90F395H/Gen2 are active targets. M90F395HA remains planned until its hardware model is established.
- Use verified firmware identity for generation-specific application addresses. File size alone cannot distinguish M90F395H from M90F395HA.
- Replace the native machine when switching profiles. Cancellation and failed loads retain the previous session and its status.
- Preserve image provenance: the supplied flash images are M90F394H and M90F395H; the supplied EEPROM originated from M90F395H. File selection does not change provenance.
- Gen1 uses a 128×155 raster, two rotated controllers and a 32-column common-address swap. Gen2 uses a 130×155 raster, one 4-bpp controller and transposed GRAM. Verify glyphs independently against each original ROM; raster dimensions do not establish measured glass edges.
- Gen2 requires three RAM regions, the fixed 32-KiB ROM mirror, CAN0 vehicle/diagnostic input and P3.7 serial data. Continuous ignition frame 0x130 remains on CAN1. Keep application addresses in `ui/firmware.py`.
- Use Exploratory I/O for desktop execution while retaining strict inspection through the API and CLI. Unmodelled registers remain explicit model limitations.
- Include at least 80M default idle instructions in Gen2 regression checks. Its R1=0x0B/0x2B LCD status mode ignores returned bits; the model's 0x00 response is a bounded convention, not measured status or busy timing. Other modes remain explicit stops.

## Desktop

- Use Qt Fusion and the system palette. The window title is exactly `Cluster Emulator`; UI text is English and numeric editors always use a decimal point.
- Use a split layout without tabs: LCD left; CAN controls, Clock and Buttons right. Stack Trip, BC and CHECK vertically directly below Clock with equal widths and consistent gaps.
- Keep Open, Read NETTODAT, Write NETTODAT and Save LCD as header buttons, with Run/Pause and Reset accessible. CPU selection appears only in Open. Show the loaded CPU, coding index and execution state in the status bar.
- Keep Vehicle, Engine, Transmission, Units and Check Control in compact separate windows. Avoid additional branding, resolution labels, explanatory panels, traffic tables, inspectors and manual LCD controls.
- Use short direct labels without middle-dot separators. Use genuine titled group boxes, explicit editor text margins, group padding and consistent layout gaps.
- Check the layout at 1120×800 and 860×640, including right-column scrolling, date/time text, dialogs, field heights and header actions.
- Select firmware and EEPROM explicitly through Open or command-line arguments. Do not choose images from fixed paths, CPU selection or sibling project contents.
- Firmware and EEPROM are mandatory desktop inputs. Enable execution only after both validate; retain the compact Open workflow without EEPROM Disconnect.
- When launching emulation, show, raise and activate the actual window and verify Running plus advancing CPU instructions. A background process alone does not establish a visible application.
- Launch user-facing desktop sessions independently of transient command processes. On macOS, use Launch Services with the project environment and verify the actual foreground window and Running state through desktop inspection.
- Treat visible emulator and flasher instances as shared user sessions. Inspect for an active transfer before any restart; never interrupt programming to verify a window. Keep automated integration tests on isolated instances, temporary images and separate ports.
- Keep display inspection separate from execution. Refresh visible content without clocking the CPU; avoid rebuilding hidden diagnostic views on each execution batch.

## LCD and controls

- Render only the firmware controller buffer and firmware display outputs. Upper and lower areas switch independently, including dark pixels and background when off.
- Decode lighting from complete serial output. Upper backlight colour applies to its active pixels and inactive background; keep the lower orange area independent. Do not equate left/right controller flags with upper/lower lighting.
- Preserve source pixel data. Exact optical leakage, colour calibration and the boundary remain presentation approximations until measured.
- Verify firmware-driven orange, yellow, red and off transitions, native PNG export and independent area switching without advancing the CPU through inspection.
- Preserve Trip GPIO and BC/CHECK press/release semantics across layout changes, Pause and Reset.

## CAN and coding

- Route CAN through the native receive filters, mailboxes and interrupts. Keep continuous CAN1 0x130 with the verified R/15/50 ignition fields; preserve source counters and deadlines through edits and coding transfers.
- Vehicle contains ignition, speed and direction. Direction sets the 0x1A0 travel field independently of the transmission selector. Provide coherent 0x1A6 distance/time counters and running RPM for the firmware's average-speed calculation; retain fractional counters on edits.
- Engine contains RPM, injection volume, coolant and oil temperature. Transmission contains P/R/N/D, Drive/Sport/Manual and gear. Use the original 0x1D2 selector/program/gear tables and alive counter 0..14.
- Keep Gear editable in Drive, Sport and Manual without an artificial six-gear cap. Enforce the actual four-bit transport width without modulo wrapping and retain the last valid source on encoding errors. Gear zero alone has the None special text; unsupported combinations may retain the guest's prior display.
- Support eight Check Control slots, combine duplicate warning IDs and preserve normal firmware priority and withdrawal. Stagger traffic sharing a mailbox. Set the guest clock once per explicit action.
- Unit selectors cover distance, temperature, consumption, time and date order through the original 0x2F7 handler and SPI profile save. Preserve other profiles and unrelated bits; do not patch RAM, EEPROM or LCD text from the host.
- Read and write NETTODAT through firmware CAN diagnostics. Keep the coding index visible through loading, messages and resets; clear stale indices for unknown firmware.
- After successful coding/unit verification and normal firmware reload, atomically persist the selected EEPROM BIN with a non-overwriting `.bak`, `.bak.1`, etc. Reject external file changes and retain the original on failed saves.
- Validate unit fields against active RAM and EEPROM while preserving current firmware BC-page bits. Tests use temporary image copies and verify backup contents and reload.
- Expose the requested OBD socket through a transport/gateway layer into real emulated CAN. Preserve the desktop layout and existing vehicle inputs. Socket replies originate from guest execution; do not substitute host success responses for unsupported jobs.
- Guest diagnostic clients use a separately routed tester address, bounded request scheduling and native CAN filters and transmit ownership. Preserve the original tester path; verify segmented traffic, cancellation, late replies and simultaneous independent testers through guest execution. Separate tester addresses do not isolate ECU-wide measurement definitions or diagnostic sessions.
- Select diagnostic ECU decoders from the extension coding record. Do not send automatic ECU identification at startup or ignition transitions; retain the original cluster server identification used by coding and programming tools.
- Diagnostic BC values share source caches and polling policies by value type. Derive active and preceding-page interest from native visibility, filtering and warning priority; coalesce shared jobs, drain accepted transfers on departure and retain failure backoff through page changes.
- Gate ECU-specific reads and BC visibility on configured supported profiles and page switches. Use one available-page resolver for navigation, producer fallback and prefetch, including saved disabled IDs and no available custom pages. Measurement errors retain enabled pages and use the native unavailable display.
- Extension coding uses guarded native DID/init table entries, checksum/default handling and original CAN/SPI writes. Keep ECU IDs stable, preserve valid reserved fields in partial updates, and verify all feature switches through write/readback and a cold reload.
- Programming follows the SP-Daten/WinKFP jobs. Signature checks and programming acceptance belong to the cluster; do not introduce host signature verification, security bypasses or invented acknowledgements.

## C and C++ conventions

### Naming and formatting

- Use English identifiers, comments and technical messages. Source filenames,
  functions, methods, parameters, variables and members use snake_case, without
  `m_` prefixes or trailing underscores.
- Use PascalCase for our classes, structures, enumerations and callback types.
  Preserve existing SDK, shared-protocol and externally visible type names.
- Use UPPER_SNAKE_CASE for macros, enum values and named protocol/ID constants.
  Local `const` and `constexpr` values keep snake_case names.
- Use four spaces, no tabs, and one statement per line. Attach opening braces
  to declarations, function definitions and control flow; write `} else {`.
  Follow the existing `.clang-format` for control-flow braces.
- Put a space after `if`, `for`, `while` and `switch`, but none between a
  function name and `(`. Surround binary operators and assignments with spaces.
- Put pointer stars and reference markers beside names: `uint8_t *buffer`,
  `const MostMessage &message` and `const char *text`. Use prefix `const`.
- Write C++ range-for loops as `for (const auto &entry: entries) {`.
  Align access specifiers with the class declaration and indent their contents
  by four spaces. Indent `case`/`default` inside `switch`, then their statements.
- Leave blank lines between function/method definitions and public header
  declarations. Group initialization, validation, I/O and cleanup logically
  with blank lines inside functions.
- Break long calls and initializers by meaning, putting arguments or fields on
  separate lines, indented by four spaces, with the closing delimiter on its
  own line. Keep lookup tables readable; do not impose an arbitrary 80-column
  limit. Preprocessor directives start at the beginning of the line.
- Use the repository's existing `.clang-format`. Do not copy formatter or
  analysis configurations from other projects without checking compatibility.

### Headers, types and implementation

- Keep C implementations as `.c` and C++ implementations as `.cpp`, with `.h`
  headers. Use matching names and directories for paired source/header files.
  Preserve intentional static/header-only helpers rather than splitting them
  mechanically.
- Use classic, package-specific include guards with matching closing comments.
  Preserve existing public/shared guard names.
- Include the matching project header first when one exists, after required
  feature macros. Use quotes for project headers and angle brackets for
  system/library headers. Include required headers directly and preserve local
  include grouping rather than sorting unrelated includes.
- Keep public declarations in headers and substantial implementations in source
  files. Keep C translation-unit helpers `static`. Use simple structures with
  direct fields where appropriate; do not add mechanical getters and setters.
- Use `uint8_t`, `uint16_t` and `uint32_t` for protocol fields and binary data;
  use `size_t`, `ssize_t`, `off_t` and SDK types where their APIs require them.
- Use `const` for immutable inputs and local values where it describes their
  lifetime and use. Preserve required `volatile`, MMIO accessors and buffer
  ownership. A style change must not alter hardware access or timing.
- In C++, use the existing standard/library facilities and appropriate
  `explicit`, `override`, `= default` and `= delete`. Use suitable RAII and
  smart pointers where they match ownership; preserve non-owning API pointers.
  Keep C resource management explicit, including error-path cleanup.
- Use C++ `static_cast` for ordinary conversions, limiting `reinterpret_cast`
  to necessary binary/C-API boundaries. Use ordinary C casts in C; preserve
  widths, signedness and protocol layout.
- Initialize state meaningfully. Declare locals near their use where the
  language standard and cleanup paths permit. Validate invalid inputs early
  and preserve existing error and logging conventions.
- Prefer direct implementations and existing helpers over speculative
  abstractions. Do not change wire formats, resource ownership or the logging
  layer as part of a style cleanup.

## Python conventions

- Use four spaces per indentation level, no tabs, and one statement per line.
  Do not combine statements with semicolons or put control-flow bodies on the
  same line as their condition.
- Use snake_case for modules, functions, methods, parameters and variables.
  Use PascalCase for classes and UPPER_SNAKE_CASE for module/class constants,
  protocol values, sizes and address tables.
- Store ordinary instance state as `self.name`, without `m_` or trailing
  underscores. Use a leading underscore for internal helpers where appropriate;
  preserve existing private fields and framework override names.
- Write identifiers, comments, docstrings, UI text and technical messages in
  English. Preserve required Qt and library names such as `closeEvent` and
  `setUpClass` rather than renaming their API.
- Leave two blank lines between top-level functions/classes and one between
  methods. Group related initialization, validation, transfer and reporting
  steps with blank lines inside functions.
- Prefer direct control flow, early validation and focused helper methods.
  Keep parsing, validation, device communication and reporting as distinct
  steps; avoid speculative wrappers and unnecessary inheritance.
- Use `@staticmethod` for class helpers that need no instance state; use module
  functions for independent shared helpers. Keep classes for related state and
  behaviour rather than grouping unrelated utility functions.
- Prefer double-quoted strings and f-strings for formatted text. Keep binary
  protocol values as `bytes` or `bytearray`, distinct from decoded text, and
  express hardware addresses, masks and protocol bytes in hexadecimal.
- Keep tables and long argument lists readable, with one entry or argument per
  line when a construct spans several lines. Follow the project Black settings
  in `pyproject.toml`: 120-character line length and Python 3.10 target syntax.
  Black controls wrapping, trailing commas and spacing; do not imitate incidental
  formatting inconsistencies in the reference.
- Keep imports at module scope, separating standard-library, third-party and
  project imports. Use relative imports inside `ui/`; preserve
  deliberate platform-conditional imports and avoid unrelated import sorting.
- Match surrounding type-annotation usage. Do not add annotations, properties,
  getters or new abstractions mechanically as part of a style cleanup.
- Use short comments to explain hardware constraints, ownership and non-obvious
  protocol decisions. Do not narrate straightforward assignments and loops.

## Markdown conventions

- Write user-facing Markdown in concise English.
- Keep the README limited to building, starting and the OBD socket connection
  for the flasher. Do not add a `docs/` directory or unrelated README sections.
- Use Build, Run and Flasher connection as README headings.
- Prefer commands, short lists and compact tables. Keep prose paragraphs to
  two or three sentences; omit explanations of obvious names and buttons.
- Document options, defaults, units, limits and behaviour needed to use or
  integrate the project. Preserve API formats, ownership rules and hardware
  constraints.
- Omit development history, exhaustive test-case lists, benchmark narratives,
  repeated caveats and implementation details without practical value.
- Keep each fact in one place and link to it. Use portable repository-relative
  links and paths instead of machine-specific absolute paths.
- Use fenced code blocks with a language identifier. Leave blank lines around
  headings, lists and code blocks. Check examples and local links after edits.

## Validation

- Review naming, ownership, error handling, one statement per line and logical spacing in addition to formatter checks.
- Check maintained C++ with the project `.clang-format` and Python with Black at 120 columns and Python 3.10 target syntax. Exclude vendor and generated files.
- Build the C++20 core and run relevant CTest and Python checks. Verify memory bounds, normal ROM immutability, explicit flash programming operations, reset addresses, CPU state and LCD decoding with meaningful fixtures.
- Verify original firmware consumption for changed CAN and coding behaviour. Distinguish transport/model tests from completed firmware programming.
- Validate register-list stack operations against independent literal stack layouts in both directions. A push/pop round trip alone can hide a shared ordering error.
- Distinguish defined instructions with missing handlers from architecturally undefined opcodes. Verify operand widths, flags and timing against the instruction manual before extending CPU execution.
- Verify reset sources independently, including watchdog delivery with interrupts disabled and the specified retention of active flash algorithms.
- Check macOS and Linux behaviour on available platforms and report unavailable checks. Documentation-only changes require command, path and link checks.
- Keep physical hardware operations outside emulator tests. Never modify selected firmware or EEPROM files merely to exercise a test.
- Build optional firmware extensions as separate BIN files with instruction-bound patch guards and reproducible page configuration. Load them directly in the emulator; preserve original inputs and signature-job behaviour.
- BC extensions use the native controller, page cycle, units, priority and SPI profile path. Keep stable custom IDs separate from display order, preserve unrelated profile bits and test independent cold-process reload.
- Custom BC icons fit inside the native cell and use its original drawing, clipping and clearing paths. Avoid vertical offsets or expanded clips; verify BC page changes, blanking and Check Control replacement against original firmware frames.
- Graphics ports retain native owner, enable and dirty gates. Compare source glyph pixels, changes in text width and complete blanking with stale cached values.
- Adding a displayed gear requires both native parser/lookup support and matching glyphs. Verify new gears, existing digits and invalid transport values through CAN and the LCD.
- Derived bitmap glyphs retain source edge samples without additional interpolation blur. Compare their sharpness with adjacent original glyphs at native pixel resolution.
- Save persistent page preferences only after the complete native profile transaction succeeds, including cross-page SPI writes. Finish pending writes before Reset, accepted Open or Close; retain the session on save conflicts.
