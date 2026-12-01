# Validating Interrupt-Driven Event Domains

When testing `eventDomain` and `ExecutionInterrupt` domains, build-only checks (verifying generated headers and `.hex`/`.uf2` linking) confirm compilation, not that the hardware interrupt vector actually fires and executes the domain's `_process` function. Use the four verification layers below depending on the test environment.

---

## 1. ELF & Disassembly Assertions (Automated Unit Tests, No Hardware)

Inspect the linked `.elf` produced by `stridec` to confirm the vector table and ISR dispatch are wired in the final binary:

- **AVR (`avr-objdump -d` / `avr-nm`)**:
  - Confirm the target vector slot (e.g., `__vector_1` for `INT0_vect`, `__vector_3` for `PCINT0_vect` on ATmega328P) is **not** aliased to `__bad_interrupt`.
  - Confirm the ISR stub calls `<Domain>_process`, and `main` calls `<Domain>_init` and `sei`.
- **Pico (`arm-none-eabi-objdump -d` on `stride_firmware.elf`)**:
  - Confirm `stride_pico_gpio_irq_callback` is linked and calls `<Domain>_process`.
  - Confirm `main` calls `<Domain>_init` and `gpio_set_irq_enabled_with_callback` (plus `irq_set_priority` when `priority` is specified).

---

## 2. Simulated Execution in `stridejit` (Fast Host Tests)

In `stridejit` tests (following the pattern in `tests/jit_gpio_tests.cpp` with `strideruntime_gpio.h`):

1. Compile the program for the JIT target and invoke `RootDomain_init`, `<EventDomain>_init`, and `PlatformLoopDomain_init`.
2. Call `<EventDomain>_process(__stride_<EventDomain>_state)` directly to simulate an interrupt firing.
3. Assert that:
   - The simulated GPIO output register in `strideruntime_gpio.h` changed as expected, and
   - Any cross-domain signal written by `<EventDomain>` is observed by `PlatformLoopDomain_process`.

*Scope*: Verifies LLVM IR codegen, domain state layout, and cross-domain shared memory, but mocks the hardware interrupt controller and vector table.

---

## 3. Instruction-Set Simulator (Automated CI Without Physical Boards)

- **AVR (`simavr`)**:
  - Load the compiled `atmega328p` `.elf` into `simavr`, step `main()` past `__RootDomain_onLoad`, `STRIDE_ISR_INIT`, and `sei()`.
  - Inject a pin transition using `avr_raise_irq` on `PORTD` bit 2 (`INT0`) or `PORTB` bit 0 (`PCINT0`).
  - Step a few cycles and assert that the output pin register (e.g., `PORTD` bit 7) toggled and the domain's SRAM state (`__stride_<Domain>_state`) updated.
- **Pico (`wokwi-cli` / `rp2040js`)**:
  - Load the `.uf2` or `.elf`, toggle the configured input GPIO pin in the simulator, and assert the output pin or USB/UART output changes.

---

## 4. Hardware-in-the-Loop (Real Arduino Uno / Pico)

- **GPIO loopback test**:
  1. Jumper a `PinOutput` pin (e.g., `D4` on Arduino Uno or `GP15` on Pico) to the interrupt `PinInput` pin (`D2` / `GP14`).
  2. Have `PlatformLoopDomain` pulse the output pin periodically.
  3. Have the `eventDomain` increment a shared counter (`Count + 1 >> Count`) and toggle an LED.
  4. Have `PlatformLoopDomain` print `Count` over serial/USB (`PrintLn`), confirming each hardware edge triggers the ISR and runs the domain computation.
- **SWD / GDB verification on Pico (OpenOCD)**:
  - Attach `arm-none-eabi-gdb` to `stride_firmware.elf` via OpenOCD, set a breakpoint on `<Domain>_process`, trigger the pin, and verify `xPSR` reports an active exception (`IPSR == 16 + IO_IRQ_BANK0`) while `<Domain>_process` is executing.
