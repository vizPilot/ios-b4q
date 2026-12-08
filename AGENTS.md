# Working on ios-b4q

- Read `NOTES.md` first. It has the current status, the verified build/validation
  results, the hardware facts and the next concrete action.
- This is a **hardware port in progress**. The tree builds and every patch
  applies, but no physical Galaxy Z Flip 4 has booted it in this workspace.
  Never write "boots", "works" or "tested" without a log from real hardware.
- Update the handoff section of `NOTES.md` after each milestone and before
  stopping. Record exact commands, output sizes, failures and what is still
  unverified. Distinguish measurements from guesses.
- Commit completed changes. Use `gh` for GitHub Actions kernel builds and logs
  when it is available; otherwise record that the kernel was not built.
- Board constants must come from the stock b4q FDT/DTBO or published SM8475 /
  Samsung sources. If a value is an assumption, say so in `NOTES.md`.

## Safety and repository rules

- Samsung's bootloader does **not** support `fastboot boot`. The shim is flashed
  to the `boot` partition (Odin AP tar or Heimdall) and the iOS root is written
  to `userdata`. Both destroy data; confirm each step with the user first.
- Keep bootloaders, recovery, modem, `persist`, `modemst*`, `fsg` and `fsc`
  intact. Back them up before any destructive step; keep the backups out of git.
- Keep device dumps, serial numbers, Apple firmware/root images and downloaded
  build trees out of git. `research/`, `dtb/`, `backup/`, `recovery/`,
  `shim/out/` and `xnu/out*/` are already ignored.
- Do not run the sweet Goodix/PM6150 drivers on b4q. Patch 0082 selects the b4q
  branches; keep those guards when touching input code.
- The `SWEET` machine-config name and `sweet_*` filenames are intentional. They
  identify the XNU board config, not the phone.
