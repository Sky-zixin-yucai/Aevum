# Tasks

Static tasks live here: control, telemetry, safety.

Rules:

- Tasks do not touch MMIO directly.
- The control task owns the 100 Hz deadline and PWM output path.
- The safety task owns the latched stop state and must not depend on telemetry.
- First cut uses static stacks and no heap.
