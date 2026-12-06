# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

# Green-Thumb: project rules

## Commands

Run `make` from WSL:

- Build & Unit tests: `make test`: build and run every `tests/<component>/test_*.c`
- Sanitiziers: `make asan` Valgrind: `make memcheck`
- A change is DONE only when all three pass. Always run them; show output.
- `make light_probe`: on-Pi BH1750 bring-up tool; needs real I2C, so `make test` doesn't run it without established connection.
- **Running the system on the Pi (systemd service, from `~/The-Green-Thumb`):**
  - Build: `make supervisor` (supervisor plus its four children); `make log_verify` for the verifier.
  - Install or reinstall the unit: `tools/install-service.sh` (`--check` only checks). Rerun it after any change to `tools/green-thumb.service`: systemd reads its own copy in `/etc/systemd/system/`, not the repo's. Never hand-type the old `sed | sudo tee` line.
  - Start / stop: `sudo systemctl start green-thumb` / `sudo systemctl stop green-thumb` (an ordered stop needs `KillMode=mixed`). `enable` / `disable` set whether it starts at boot.
  - Logs: `sudo journalctl -u green-thumb --no-pager -n 40` (always `--no-pager`, or the output opens in a pager; press `q` to leave one).
  - After a stop: `./build/log_verify --sent 0..B /var/lib/plantpi`, with B the `last_seq` from the last `hub_stop` line (0 as the start assumes the run began with an empty `/var/lib/plantpi`; move old logs aside first).
  - Commands given for the Pi contain no `$`: they get lost on the way to the Pi terminal, so write paths out in full.
- Library `.c` files compile once into `build/obj/` (sanitizer builds: `build/asan/obj/`); tests and programs link those objects. `make -j` is safe for parallel builds; on the `/mnt/c` checkout `make -j4 test` builds far faster than serial.

## Layout

- `include/`, `src/` and `tests/` each split into the same component folders: `common/` (shared by several processes: ipc, heartbeat, gt_log, listen_sock, log_record, i2c_bus, sensor_health), `analysis/` (offline plant-care analysis: `plant_analyze`, log reader, soil summary), `hub/`, `light/`, `soil/`, `storage/`, `supervisor/`, `verify/` (offline log verifier).
- New code goes in the folder of the process that owns it; if two or more processes use it, it goes in `common/`. Tests go in the same folder as the code they test.
- Shared test helpers (`check.h`, `fake_*.h`, `soil_loop_harness.h`) stay at the top of `tests/`.
- Includes stay bare (`#include "hub.h"`): the Makefile adds every `include/*/` folder to the search path, so header names must stay unique across folders.
- Process `main()`s live in `src/<component>/<name>_main.c` and each needs its own Makefile rule; library files and tests are picked up automatically.

## Tests

- **One file per driver operation**, each its own binary and the Makefile picks up any new `tests/<component>/test_*.c` automatically.
- **Case IDs** are `<prefix>-NN`, where the prefix names the driver and operation. Follow the same pattern for new drivers and name each test function after its ID (`test_lso03_...`), list the IDs in the file's header comment, and head each case with a `/* ---- LSO-03: ... ---- */` comment.
- **Test bodies** are `void` and use `CHECK` / `CHECK_EQ` from `tests/check.h`. Each file ends with a `test_case_t` table and `int main(void) { return RUN_TESTS(tests); }`. Each case prints `[ID] name PASS/FAIL` and the file prints `N/M tests passed`. Keep names under 45 characters so the PASS/FAIL column lines up.
- **`make test` runs every binary** even after a failure, then prints `FAILED: <binaries>` and exits nonzero.
- **Hardware is faked** with `tests/fake_i2c.h`, which scripts read data and injects write/read failures.

## Hard Constraints 
- NEVER weaken, skip, or delete a test to make the suite pass. If a test looks wrong, stop and explain why instead.
- Do not modify or implement code without explicit approval.
- Do not write single-letter or overly generic variable names  

## Style
- -Wall -Wextra -Werror must stay clean. No VLAs.
- Prefer the smallest diff that passes. Do not refactor unrelated code.
- Every non-obvious loop gets a one-line invariant comment.

## Workflow
- For any multi-file or algorithmic change: propose a plan and wait for approval before editing.
- build tests first always, then implementation.
- hardware-specific code (GPIO/sensor access) can only be exercised on the Raspberry Pi itself, so keep sensor I/O separable from logic that can be tested on a dev machine once code exists.
- Users are new to C, when writing variables it helps to explain C types that have not yet been seen / implemented in the codebase.
- Comments above method headers and an overall short class description are helpful for deriving meaning in the codebase.


