# PROMPTLOG: Lucas (TPD3), DRAFT

Annotated log of how I worked with Claude Code on Green-Thumb during TPD3
(2026-12-06 to 2026-12-09). The raw sessions are in
`Transcript_History/Lucas-TPD3-Transcripts/`. Each episode below names its
session file so a reader can check the full exchange.

> **Draft notes (delete before submitting):** lines marked `[TODO]` need my
> own words: what I was thinking at the time, or a detail only I know.

## Requirement checklist

| Requirement | Where |
|---|---|
| 6–10 annotated episodes | Episodes 1–8 |
| 1 review of a partner's work | Episode 5 (Lily's DESIGN.md and soak data) |
| 1 rejected/modified diff | Episode 1 (three rejected plans), Episode 6 (modified commit) |
| 1 debugging session using hardware feedback | Episode 3 (false alert found on the Pi) and Episode 4 |
| 1 revised plan | Episode 2 (SMS replaced by web notifications) |

## How I worked (summary)

- **Plan first, then tests, then code.** For every multi-file task I pasted
  the task's bullet list and asked for a plan before any edits. I approved
  plans step by step ("yes go ahead with step 3").
- **Lily's DESIGN.md is the spec.** After Episode 1 I told Claude to follow
  DESIGN.md and to tell me about its gaps in chat, not in project files. Claude
  saved this as a memory so later sessions followed it too.
- **Hardware is the final check.** Claude can only build and test in WSL. Any
  I2C, systemd or timing behavior got checked by me on the Pi, and I pasted
  the output back.
- **Three checks before "done".** `make test`, `make asan` and
  `make memcheck` (CLAUDE.md rule).

---

## Episode 1: Partial-day light analysis (plan rejected three times)

**Session:** `ce2f2c65-…jsonl` · **Type:** rejected/modified diff

**Context.** `judge_day()` in `src/analysis/analysis.c` raised
`analysis_insufficient_data` on the first and last day of every log, and it
scaled partial days up to 24 h. That could produce false `low_light` alerts.

**Prompt.**
> Correct daily light analysis behavior when the recorded observation window
> does not cover an entire day … Review judge_day() and roll_day() …

**What happened.** Claude asked how much coverage a day needs before it gets
a light verdict. I rejected its question and its plan three times, and each
rejection changed the plan:

1. *"I want you to always follow how it is in the design.md that lily made."*
   Claude rewrote the plan around DESIGN.md's rules instead of its own.
2. *"Before we move on from now on in any plan we make if there is something
   that has a placeholder or is unsure from the design tell me so i can ask
   lily later."* Claude responded by adding "flag for Lily" notes to the
   project files in its plan.
3. *"no i dont want you to flag anything in the project for lily just tell me
   while making the plan."* Claude took those edits back out and listed the
   gaps in chat only.
4. *"If you recommend something other than 50 that you think makes sense …
   just inform me."* Claude raised required coverage from 50% to 90%, kept it
   marked as a placeholder, and said so clearly.

**Outcome.** Tests first (new `test_analysis_partial_day.c`, APD-01 to 10;
ALD-09 to 12). They failed on the old code for the right reason, then passed
after the fix. ALD-04/06 stayed pinned to the old 50% rule, so their meaning
didn't change. All 117 test binaries passed; asan and memcheck clean.

**Annotation.**
- A rejected plan costs almost nothing, but a rejected commit costs a lot.
  Rejecting at the plan stage is where I had the most control.
- My second instruction was ambiguous. "Tell me so I can ask Lily" was read as
  "write it down in the project." Being exact about *where* output goes
  matters.
- Claude saved rule 3 as a persistent memory, and later sessions followed it
  without being told again.
- [TODO] Why I preferred not to put Lily flags in the repo.

---

## Episode 2: Replacing SMS with web notifications (revised plan)

**Sessions:** `cab451ef-…jsonl` (original SMS plan, 8 steps) →
`5917913a-…jsonl` (revision) · **Type:** revised plan

**Original plan.** A `plant_notify` child process that sends Twilio SMS
alerts (dry soil, low light, watering detected), with retry, cooldown, dedup
and an outbox. It was built over 8 approved steps.

**Why it changed.** The SMS provider didn't work out for us in practice.

**Prompt.**
> I have decided to instead use the notification panel on the webpage … the
> text partner we were using just didn't work out. I want all the code that is
> not needed from the sms system earlier to be stripped from the project.

**What Claude found before planning.** The web server already computed its
own notifications from the same analysis engine. It borrowed only two pieces
of `src/notify/` (`notify_msg`, `log_tail`). So the revision was mostly
removal:

- Delete the SMS process (about 3,000 lines of code and 3,500 of tests).
- Move `notify_msg` and `log_tail` into `web/` along with their tests.
- Remove the notifier child slot from the supervisor.
- Claude listed **every test it planned to delete** and why, because
  CLAUDE.md forbids deleting tests to make a suite pass. These tests only
  covered removed code.

**My modification.** *"i like brighter spot and delete it if it doesnt do
anything anymore"*: kept the "Try a brighter spot." wording and approved
deleting an unused CSV.

**Annotation.**
- The revised plan was cheaper than the original because it started with
  "what already exists?" instead of "what do I need to build?".
- Claude didn't just delete supervisor test SUO-09. It changed it to check
  that the old `-N` flag is now *rejected*, so an old unit file fails loudly.
  That was better than what I asked for. (It also exposed a bug: Episode 7.)
- [TODO] What I learned about choosing an external dependency (Twilio)
  before testing it end to end.

---

## Episode 3: False insufficient-data alert from a Pi run (hardware debugging)

**Session:** `b11c3abf-…jsonl` · **Type:** debugging session using hardware feedback

**Hardware finding (mine).** Running at commit `b5b4f62` on the Pi, a healthy
5-minute recording produced a false `analysis_insufficient_data` alert:

| | Value |
|---|---|
| Light readings / soil readings | 317 / 6 |
| Recording duration | ~316 s |
| Calculated observation window | ~360 s |
| Reported light coverage | 88% (needs 90%) |

I gave Claude these numbers and suspected the soil sensor's 60 s period was
stretching the window.

**Root cause (Claude).** `record_end_us()` treated every reading as covering
one full sensor period after its timestamp. The last soil reading at ~300 s
pushed the window end to ~360 s. Only the final day was affected.

**Fix.** A soil reading now counts only up to its own timestamp. Light
readings and GAPs still extend the window, so real missing light is still
caught.

**Tests first.** `test_analysis_mixed_window.c` (AMW-01 to 08) uses the real
1 s / 60 s periods. AMW-01 reproduces the Pi run exactly. The tests failed
before the fix and passed after it:

| Case | Before | After |
|---|---|---|
| 01 Pi run's shape | false alert | no alert, partial day |
| 05 light silent, soil continues | alert at 55% | alert at 66% (correct) |
| 07 Pi run across UTC midnight | false alert | no alert, 2 partial days |

**Verification on hardware.** I replayed the original Pi logs; zero
insufficient-data alerts.

**Annotation.**
- This bug was invisible in unit tests because every earlier test used one
  sensor at a time. Only real hardware, with both sensors at their real rates,
  showed it.
- The 90% threshold from Episode 1 is what made the bug show up. That's an
  example of one fix exposing a hidden assumption somewhere else.
- [TODO] How I noticed the 88% number on the Pi.

---

## Episode 4: Restart-storm test (WSL first, then the Pi)

**Session:** `b11c3abf-…jsonl` (second task)

**Prompt.** Extend `tools/child_faults.sh` so it verifies the supervisor
stops runaway restart loops: at most 25 restarts in 10 minutes, delays that
follow the backoff, and other processes stay up.

**What Claude did.** It added a `storm` mode that replaces the target with a
stub that exits immediately, writes one CSV row per start, and prints a
PASS/FAIL line for each check. It also ran **two negative checks**:
deliberately wrong limits, which failed as they should. That proves the checks
can actually catch a problem.

**Hardware feedback (mine).** I ran `storm soil 600` and `storm hub 600` on
the Pi and pasted the output:

- 10 restarts in 10 min (limit 25); backoff of 1 → 2 → 4 → 8 → 16 → 30 s,
  then 5 min; 11/11 starts within policy.
- `log_verify`: 601 light records stored, `lost=0`.

**Something I hadn't asked about.** Claude noticed `Failed to stop
green-thumb.service: Unit green-thumb.service not loaded` in my output. The
systemd unit wasn't installed on the Pi. It didn't affect the result, but
Claude told me to rerun `tools/install-service.sh` before the next soak.

**Annotation.**
- Pasting the full Pi output, not just "it passed", let Claude catch a setup
  problem I'd missed.
- Claude also pointed out the work was on the previous task's branch
  (`fix-partial-day-false`). [TODO] Did I move it to a new branch?

---

## Episode 5: Reviewing Lily's work (DESIGN.md and soak data)

**Sessions:** `7bb632ce-…jsonl`, `957e5403-…jsonl` · **Type:** review of a partner's work

**Part A: DESIGN.md cross-references.** I asked Claude to check whether the
analysis code matched Lily's DESIGN.md, with *"Do not edit anything, Do not
commit anything."* The review found:

- `analysis.h`, `plant_analyze_main.c` and `log_read.h` cited evaluation
  sections V9–V12 that no longer exist; they should cite C3. `log_read.h`
  wasn't in my task list, but it had the same mistake.
- `analysis.h` said "DESIGN.md gives no number" for the missing-data
  threshold, but DESIGN.md now gives 50% (as a placeholder).
- CLAUDE.md's Layout section was missing the `analysis/` folder.

Claude stopped and waited for "go" even after the plan was approved, because
my no-edit instruction was still in effect. Then it couldn't run the checks
(WSL wasn't reachable from that session), and it **said so** instead of
claiming the task was done. I ran them myself.

**Part B: Calibration from Lily's 48 h soak.** The calibration task needed
a dry-soil reading. Lily ran the soak, so I couldn't take one:
> i cant get these numbers since this was done by lily just do the best with
> what you have during the soak the plant was only watered once at the beginning

Claude wrote `soak/readings/soil_stats.py` (standard library only, so anyone
can rerun it). It derived the thresholds from Lily's data and wrote them up
in `notes/Calibration.md`. It also replayed the soak log through
`plant_analyze` for a grid of plant profiles.

**Annotation.**
- Reviewing a partner's spec turned up stale references in *our* code, not
  errors in hers. The spec had moved on and the comments hadn't.
- When the partner's data had a gap (no dry reading), the honest move was to
  document the gap and the approximation, not to invent a number.
- [TODO] Feedback I gave Lily, or questions I took to her from the
  "placeholders" lists.

---

## Episode 6: GitHub push protection blocked the SMS branch (modified commit)

**Session:** `cab451ef-…jsonl` · **Type:** modified diff

**Context.** Pushing `SMS-Imp` failed with `GH013 … Push cannot contain
secrets`. The flagged item was a **Twilio Account SID** in `sms_config.h` and
three test files (commit `864afcb`).

**What Claude did.** It searched the commit and working tree for my *real*
credentials first. They weren't there. The flagged value was the fake SID
`AC0123…` that it had written as test data. It had the exact shape of a real
SID, so the scanner couldn't tell the difference. Claude gave two options:

1. Mark it as a false positive on GitHub (needs bypass rights).
2. Change the diff. Write the fake SID as `"AC" "0123…"`; C joins adjacent
   string literals at compile time, so the tests get exactly the same value
   but the scanner no longer matches it.

**Earlier in the same session.** When I pasted the real Twilio credentials,
Claude refused to put them in any repo file. It pointed out that
`Transcript_History/` is committed to git, so the token would leak once this
transcript was pushed. It told me to keep them in `/etc/green-thumb/sms.conf`
on the Pi and to rotate the token. (The transcript in the repo is redacted.)

**Annotation.**
- Fake test secrets should look obviously fake, or the tooling treats them as
  real.
- Committing transcripts as coursework is itself a secrets risk. [TODO] Did
  I rotate the token?

---

## Episode 7: CI memcheck failure after removing SMS

**Session:** `5917913a-…jsonl`

**Prompt.**
> the valgrind memcheck in github failed here `make: *** [Makefile:214:
> memcheck] Error 1`

**What happened.** Claude checked the CI log first to confirm it was the same
failure it had already seen locally. The cause was a stale-memory bug in the
supervisor's option parsing, which the rewritten SUO-09 test (Episode 2)
exposed under Valgrind. Claude fixed the code and left the test as it was.

**Result.** 144/144 test binaries pass in `make test` and `make asan`;
Valgrind reports 0 errors across 152 runs.

**Annotation.**
- Changing a test instead of deleting it kept coverage that caught a real bug.
- Running memcheck in CI as well as locally paid off: it caught what I would
  have merged.

---

## Episode 8: Socket-disconnect injection, verified on the Pi

**Session:** `84bc2918-…jsonl`

**Prompt.**
> Extend the fault-injection testing infrastructure to evaluate recovery from
> Unix domain socket disconnections independently of process termination …
> lets start with the plan

**Process.** Plan → approval → implementation tested in WSL. Claude was
explicit that the sensor → hub disconnects "haven't been exercised at all"
until they ran on real hardware. I ran `tools/child_faults.sh disconnect
light 5` (and the other targets) on the Pi and pasted the results.

**Outcome.** All five Pi runs passed with 0 failed checks; results recorded
in `notes/SoakTargets.md` under C4.

**Annotation.**
- Claude kept "passes in WSL" separate from "done", which matched the
  CLAUDE.md rule about keeping hardware-specific work on the Pi.
- [TODO] Anything surprising in the reconnect timing on the Pi.

---

## Lessons across the episodes

1. **Reject early.** Every correction in Episode 1 happened at the plan
   stage, where it cost nothing.
2. **Real hardware finds the bugs that matter.** Episodes 3, 4 and 8 all
   needed Pi output that WSL couldn't produce.
3. **Paste full output.** Claude found things in my pasted logs that I didn't
   ask about (Episode 4's missing service unit).
4. **Test rules protect you.** The "never delete a test to pass" rule forced
   Claude to change SUO-09 instead of dropping it, and that test found a real
   memory bug (Episodes 2 and 7).
5. **Be exact about where output goes.** "Tell me" and "write it in the
   project" are different instructions (Episode 1).
6. [TODO] One more lesson in my own words.
