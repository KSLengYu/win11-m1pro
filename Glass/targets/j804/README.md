# J804 target

J804 is the MacBook Pro with the T8152 SoC. Windows on J804 runs as
the only guest of an EL2 hypervisor carrier, not on bare metal, and it is
not selected through `abg`: there is no `target.json` here, because
`aurora.target.v2` assumes an Aura + Mu boot runner and J804 boots through
the carrier and its own session scripts instead.

| Path | What |
|---|---|
| `windows/` | the Windows profile: model, status, build, failure modes |
| `windows/drivers/m6input` | the input HID minidriver (keyboard, pointer, consumer keys) |
| `windows/tools` | host session, image and QEMU tools |
| `pins.json` | the companion branches in aura, Mu and Mesa |

Nothing under `targets/j804` changes a shared driver, the shared solution or
`tools/one-tree`.
