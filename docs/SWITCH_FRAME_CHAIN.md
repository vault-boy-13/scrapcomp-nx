# Continue frame trace

From scrapcomp-nx on Windows with the usual sys-autopilot-plus connection, saved Continue scene and stock clocks. Use an authorized benchmark session. The normal runner can replace the installed NRO and restart the game. Keep the camera still.

```powershell
rtk proxy .venv/Scripts/python.exe -B tools/check_switch_perf.py --frame-chain --stock --seconds 4 --restart
```

With a matching diagnostic binary already in Continue use --live instead of --restart. For a known archived pair add --manifest path/to/manifest.json. Requires the new scrap_hitch_chain symbol. Flags default to off. The runner verifies the artifact, records control/window.json with tracing off, then window.json with tracing on in the same process, disables flags and reads the rings. Use 3 seconds if 4 overflows. If the connection is lost during capture, check flag cleanup before measuring again. Restarting clears the flags.

Replay and negative test on a complete capture (replace DIR with the printed evidence directory).

```powershell
rtk proxy .venv/Scripts/python.exe -B tools/analyze_switch_chain.py DIR
rtk proxy .venv/Scripts/python.exe -B tools/check_switch_chain.py DIR
```

Check camera landmarks in control/before.jpg and before.jpg, draws, clock endpoints, event losses, offset consistency, complete list and fence counts in chain.md and joined-summary.json. Do not compare diagnostic runs as performance baselines. joined.json retains packet IDs, wait status, retire intervals, submit packet numbers and observed fence returns. All wall offsets use the previous host Present return. CPU counters sampled just after that boundary may include next-frame work. Overlap bounds assume the small sampling skew is negligible.

The existing CPU ring stores start/end in 19.2 MHz ticks, payload, sequence, kind, value and thread. In chain mode kind 1 carries scan ID and DMA_PUT, 2 packs scan ID and timeout with wait status, 4 carries Swap ID and sampled PUT, 5 retains guest callers, 7 reports retire count, and 6/8/9/10 carry packet ID in the high word and flip number in value. Submit and fence use low 32 bits of the original list tick within a flip. GPU timestamps measure durations only. A successful fence return is an upper bound on completion. GIL records below 0.1 ms are filtered. A retire inside a wait is observed evidence, not an OS scheduler wake timestamp.

Near33 and near50 exclude intervals with ≥1 ms main GIL wait. Normal includes all intervals ≤55 ms with <1 ms GIL wait. Tables report independent quantiles. Do not add columns. An isolated off/on pair includes natural workload variance.
