# Core-suite baselines

No snapshot is committed for the core suite. Use `run_eval.py --comparison-only` for matched
comparisons. After a complete result is reviewed and the exact implementation is committed,
`--update-baselines` publishes one coherent set from that clean commit. Baseline-gated runs
intentionally fail closed until every required clip has a current snapshot.
