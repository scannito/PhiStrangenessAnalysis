# The 2024 redo: K0S and π selections aligned with the preliminary

Status, 16 December 2026: comparison done, nothing changed yet in the configurations or the producer. Parked by the
owner, to be resumed.

## Why

The redo of the 2024 comparison (`blocks_2024_epswin.json`, `preliminary.json`) needs only the K0S and the π: what is
compared is the K0S/π ratio. The owner wants the K0S selection to reproduce the preliminary's as faithfully as
possible. In principle the MC corrects any selection, but only where it describes the variables that are cut on, and
for the π it does not everywhere (the 9 % step of the MC efficiency at 0.5 GeV/c, the K/p losses at 2-3 GeV/c:
`OLD_VS_NEW_ANALYSIS.md`, section 4). The same selection in both removes that question from the comparison.

The selection enters the MC efficiency trains as well as the data, so the order is:

1. align the selection (producer code where needed, then the configurations of data, MC and MC WTrigger alike);
2. MC train, then `mc_correction_task_2024_epswin` and `_wtrigger_epswin`;
3. upload the maps to CCDB (`Users/s/scannito/EffMaps/pp24/h2EffMap`, never the old `Efficiencies/pp24`);
4. data train, then the 2024 chain and `run.sh`.

The Corrections made from the 10 December MC are not valid for a changed selection.

## Sources

- The preliminary: `~/alice/claude-sandbox/old-vs-new/old_selections.md`, from the train records (data wagon 25399,
  records 369237 and 377819; MC wagons 25002, 25003, 26355, 26359, records 369417, 369418, 377169) and the task
  `phik0shortanalysis.cxx` at O2Physics `10cef7b73`.
- The new analysis: `~/alice/claude-sandbox/old-vs-new/new_selections.md`, from the December trains (data 819517,
  wagons 66309/66253; MC 818909; MC WTrigger 818910) at O2Physics `36fded884`. The 2024 configurations
  (`configurationCorrelations_2024.json` and companions, copies in `~/alice/claude-sandbox/hy-configs-2024/`) are
  those wagons with three changes that touch no selection (converter v001→v002, `ccdbEfficiencyPath`,
  `perPeriodEfficiency` 0).
- Option names checked in the current `phiStrangeCorrelator.cxx` (line numbers as of 16 December 2026).

## K0S: configuration values only

| cut | preliminary | new (December trains) | to reproduce the preliminary |
|---|---|---|---|
| \|DCA±\| to PV (pre-filter) | > 0.1 cm | > 0.06 cm | `dcaPosToPV`, `dcaNegToPV` = 0.1 |
| DCA between the daughters | < 1.0 | < 0.5 | `dcaV0Dau` = 1.0 |
| decay radius | ≥ 0.5 cm | ≥ 0.9 cm | `decayRadius` = 0.5, **and** the builder's `v0radius` in `propagation-service` ≤ 0.5 (0.9 today: it would cut first) |
| cosPA | ≥ 0.98 | ≥ 0.98 | same |
| daughters' TPC crossed rows | ≥ 80 | ≥ 70 | `minNCrossedRowsTPC` of the V0 group = 80 |
| daughters' TPC found clusters, χ²/cl, \|η\| | 70, 4, 0.8 | 70, 4, 0.8 | same |
| cτ | none | ≤ 20 cm | `applyCtauCut` = 0 (it also acts on the Λ, not needed here) |
| Armenteros | none | qT ≥ 0.2\|α\| | `applyArmenterosCutK0S` = 0 |
| Λ veto | none | none | same |
| daughters' PID | \|nσTPC_π\| ≤ 4, data only | the same | same |
| \|y\| | ≤ 0.5 | ≤ 0.5 | same |
| minimum pT | 0.1 | 0 | `minPtK0S` = 0.1 (indifferent: no bin below 0.1) |

Not a selection, and kept: the preliminary had no K0S mass window (the mass was an axis); the new analysis takes
[0.475, 0.515] with the purity.

## π: one difference is in the code

| cut | preliminary | new | to reproduce the preliminary |
|---|---|---|---|
| global track (inner-barrel ITS hit included) | **not required** | `isGlobalTrackWoDCA()` **always**, no switch (producer, line 1295) | **a producer change**: a switch like the kaons' `cfgGlobalWoDCATrack` (line 172) |
| ITS clusters, ITS χ²/cl | ≥ 4, ≤ 36 | ≥ 4 (the χ² inside the global track) | same once the global track is optional |
| TPC found, crossed rows, χ²/cl | 70, **80**, 4 | 70, 70 (inside the global track), 4 | with the switch, a crossed-rows cut at 80 for the π |
| K/p rejection | **none** | 3σ rejection (TPC, and TOF from 0.5) | `pidTPCMaxHadrons`, `pidTOFMaxHadrons`: the logic in the current code (line ~1251) differs from what `new_selections.md` describes; re-read it before choosing the values |
| DCAxy, DCAz, TOF from 0.5, \|η\|, \|y\| | the same | the same | same |
| minimum pT | 0.15 or 0.3 (per record) | 0.2 | indifferent: the ratio is measured from 0.2 to 3 |

The global track and the K/p rejection are two of the candidates found for the difference in the π efficiency
(`OLD_VS_NEW_ANALYSIS.md`, section 4: the inner-barrel hit and the K/p rejection).

## Left to decide

- The K0S alone (configuration values), or the π too (the producer switch first).
- Whether the event selection and the definitions of the efficiencies, which differ too (`old_selections.md`,
  sections 7 and 8: sel8 in data against TVX+TFB in MC, a generated φ of any decay, the generated Δy), are part of
  this alignment or stay as differences of method.
