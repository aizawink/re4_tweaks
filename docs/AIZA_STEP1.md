# Aiza Step 1 - Launch diagnostics

Base: Aiza Chaos v4 Release (ebbc897a1ccf17e795b87c16b890bcf52ab37c19).
No changes to the original branches or native trainer settings.

Changes:
- Accept initialized, transformed, modeled, non-scripted whitelist humanoids with ESL index 255 during normal gameplay.
- F7 emits [AIZA_STEP1] scheduler, actor scan, block reason and result logs.
- Do not scan an unavailable enemy pool; retain gameplay/cutscene safety gates.
- Add regression tests for a native non-ESL Ganado, merchant, missing transform and scripted actor.
- This is NOT a cutscene flight implementation.

Test:
1. Back up Bin32/dinput8.dll, dinput8.ini and re4_tweaks before installation.
2. Use the Release DLL and matching configuration files from CI on this branch.
3. Enable Trainer, open Aiza Chaos, choose Space Program, close F1.
4. Stand near a living Ganado and press F7 once. Repeat once in a cutscene for the read-only probe, if the scheduler is still active.
5. Send dinput8.log or F2 lines containing [AIZA_STEP1] and [Aiza Chaos].
6. Verify candidates, launched, actual movement, and whether a cutscene blocks the runtime. Do not mark PASS from a compilation alone.

The native game must be tested on a Windows PC. No arbitrary flag/offset changes.
