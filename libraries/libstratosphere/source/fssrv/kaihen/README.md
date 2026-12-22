LayeredFS's RomFS composer and ExeFS view from kaiHEN
(https://github.com/ouncebrew/kaihen, `layeredfs/`, commit 94ad64a, GPL-2.0-only and ISC).

The files are unchanged but for `romfs_compose.cpp`, which allocates through
`allocator.hpp`. `../fssrv_emulator_layered_fs.cpp` uses them.
