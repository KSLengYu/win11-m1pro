# j813-display-record-flush: which J813 owner record writes flush the key

This is harness entry H-U3 of the 0.20.3.0 design (A0). No other workflow
reaches `AppleDisplayDirectSessionPlatform.c`'s record writes:
`j813-unified-power` stubs `ZwFlushKey` and takes only two other functions.

```
/opt/homebrew/opt/python@3.11/bin/python3.11 -I -B \
  integration/j813-display-record-flush/run.py --out build/record-flush [--mutants]
```

`run.py` extracts the following from the source text and never rewrites it:
- `J813sWriteRecord`, `J813sWriteRecords` and `J813sClampUs`;
- the macros `J813S_OWNER_ARM` and `J813S_RECORD_PERIOD_US`;
- the gate-arm constants from `AppleDisplayDirectSessionCore.h`;
- the service thread's record block, from the `Dirty` exchange through
  `LastRecord = Now;`;
- the record-write call expression of each other caller, taken from its own
  function: crashlog, gate, owner start, collect, burst and stop.

`e2e.c` includes the extracted code after a kernel model. The model's
registry counts:
- `ZwSetValueKey` per value name;
- `ZwFlushKey` against the value last written. Every flush in that file
  follows the write it makes durable.

The run compiles with the host clang (`-Werror`, ASan, UBSan) and runs.
`result.json` records:
- the sha256 of every input;
- the commands;
- every case, as `CASE PASS|FAIL name | row`;
- the failure lines, as `FAIL case: check`;
- the mutants, with `--mutants`.

## Limits

- Only the extracted text runs. The rest of each caller is not exercised, so
  its preconditions are not either: the session, the lock, the thread.
- The registry is a model. Durability is not observable here; only the calls
  are.
