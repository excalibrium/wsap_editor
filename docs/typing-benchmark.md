# Typing latency benchmark (0.2.0)

**Status:** Measured during `0.2.0` development; raw samples are stored in [`typing-0.2.0.tsv`](typing-0.2.0.tsv).

During `0.2.0` development, a 21-keystroke trace recorded process CPU time from the key callback after XKB processing through Vulkan frame submission. The virtual displays ran at 60 Hz; GPU completion, compositor scheduling, and display latency fall outside this CPU measurement.

## CPU time per keystroke

| Stage | Median | 95th percentile |
|---|---:|---:|
| Key callback through frame submission | 413.40 µs | 520.51 µs |
| Drawing, included in key-to-submission total | 172.06 µs | 231.29 µs |

## Workload and environment

Input arrived at 20 keys per second in a 9,938-line C file with the terminal panel visible and a second `wsap_editor` window idle on the second display. Neither widget measurement nor layout placement ran for any of the 21 keystrokes.

| Test parameter | Configuration |
|---|---|
| Displays | Two virtual 5120 × 2880 outputs at 200% scale under headless Sway |
| Hardware | Ryzen 7 9700X and Radeon RX 9060 XT with RADV and the [`wsap_editor` Mesa profile](../assets/70-wsap-editor.conf) |
| Power profile | Power saver |
