# libntfs (vendored)

Unmodified Wii U port of ntfs-3g by Dimok and Rhys "Shareese" Koedijk, taken
from <https://github.com/dborth/libntfs> at commit `acdd224`.

The sources are compiled directly into the application (`Makefile` defines
`HAVE_CONFIG_H` for `config.h`). Raw block access goes through libmocha's
`Mocha_usb_disc_interface` (see `ntfsinternal.c`), so the only external
dependency is libmocha, which the application already links.

`ntfsMount()` registers a `devoptab` entry; `NtfsUsbManager` mounts the first
NTFS partition as `ntfs_usb:/`.

Licensed under the GNU GPL v2, see the project `LICENSE`.
