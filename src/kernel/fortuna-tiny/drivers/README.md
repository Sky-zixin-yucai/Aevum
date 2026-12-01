# Drivers

External parts live here: TB6612FNG, N20 encoder, MPU6050, OLED, ESP-01S.

Rules:

- No SoC pin mux or register pokes in this directory; board code owns those.
- A driver gets a board-provided bus/pin handle, not a global pin number.
- Probe failure returns an error; the safety task decides whether motion is
  allowed.
