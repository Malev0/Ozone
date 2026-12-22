# kaiHEN on the emulator

`hen-emulated-firmware.patch` changes kaiHEN's HEN (https://github.com/ouncebrew/kaihen,
commit 94ad64a, GPL-2.0-only) to run on this branch's firmware. Apply it to that commit with
`git apply`, build HEN as usual and put it at `sdmc:/kaihen/bin/hen/main`.

[NOT STOCK] On a console HEN patches FS and the loader in memory. Here our FS does that work, and
HEN asks for it through private fsp-srv commands (65100 to 65106). HEN tells the two apart at run
time. Unlike a console:
- `sdmc:/kaihen/layeredfs/cache/` is not written.
- The 6 MiB limit of a mod's view is not enforced.
- Launching homebrew through a Switch 2 game, and the attach module, are untested.
