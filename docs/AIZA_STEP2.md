# Aiza Step 2 - Auto Fire and BRRRT

Cumulative stage 1 + stage 2. The original branches are unchanged.

- Auto Fire repeats a held Aim + Fire request without changing the configured native shot timer or animation speed. BRRRT retains repeat plus the existing timer/animation acceleration.
- Normal-handgun wep02 uses the known native trigger test from Gameplay.cpp (same pattern used in the earlier Aiza handgun experiment). Other supported firearms retain the scheduler input-bit path. Matilda's existing burst-input path is preserved.
- No aim-only firing, reload bypass, arbitrary weapon memory offsets, or direct projectile creation.
- F2/dinput8.log: [AIZA_STEP2] logs hook installation, aim/held detection, item ID, timer, native check count, accepted native repeats and observed magazine ammo decrease. A native trigger acceptance is not proof of a projectile. Ammo decrease is not measurable with infinite ammo on.

Test in ordinary gameplay: F1 -> Trainer -> Overrides -> Aiza Chaos. Master ON, turn all unrelated features off, start with normal Handgun. Auto Fire ON and BRRRT OFF, hold Aim+Fire for 2-3 seconds, then release. Repeat with BRRRT ON, multiplier 12, then 30. Temporarily turn native and Chaos infinite ammo OFF to count actual rounds; test with ammo ON afterwards. Verify release, no aim-only shots, reload, switching weapon, F6 OFF, F7 stage 1 regression. Try shotgun/TMP/rifle separately: the new direct hook is handgun-only. Send [AIZA_STEP2] logs if rate is unchanged or the game does not shoot.

Native gameplay is not proven by automated stub tests or CI. Cutscene flight remains out of scope for this stage.
