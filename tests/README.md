# Crow alarm panel tests

Use ESPHome 2026.11.3 on PATH, Python 3 and a C++20 compiler. From the repository root run `python3 tests/run.py`.

The runner generates a temporary ESPHome host project and builds the component with simulated GPIO and a controllable clock. It replaces the platform entry point and does not upload firmware. All inputs in this directory are synthetic.

The suite checks the order of panel and output reports, request expiry, bounded pre-transmission retries, interrupted sends, manual cancellation, restored state, clock validation and the distinction between MEM faults and event history. An offline pass cannot verify physical panel responses or the accuracy of estimated historical timestamps.
