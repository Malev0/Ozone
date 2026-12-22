From kaiHEN (https://github.com/ouncebrew/kaihen, commit 94ad64a, GPL-2.0-only and ISC):
LayeredFS's RomFS composer and code mount (`layeredfs/`), and HEN's parser of kaihen.ini
(`hen/source/config.*`).

The files are unchanged but for `romfs_compose.cpp`, which allocates through
`allocator.hpp`. `../fssrv_emulator_layered_fs.cpp` uses them.
