# RootFS — files every image carries at fixed paths

Each top-level directory here is copied as-is into the root of every image
(LiveCD, the install payload and the install disk image) by `STAGE_ROOTFS` in
the top-level `Makefile`. This file itself is not copied.

They used to be compiled into the kernel (`Kernel/Source/Core/vfs/EtcFS.c`),
which made fixed userland configuration -- and one application's font
choice -- part of the kernel binary. The kernel generates no `/etc` file any
more: `/etc` is a writable tmpfs layer (an overlay mount) over the boot
medium's, so a lookup falls through to these files, a directory listing shows
both, and what the system writes at run time lands in the tmpfs layer over
them. `/etc/hosts` and `/etc/resolv.conf` here are the defaults until
`com.ImplusOS.dhcpclient` replaces them with the DHCP lease's values.

The files are staged after the Linux runtime's `/etc`
(`Vendor/LinuxRuntime`), so a file here takes precedence over a package's
file of the same name -- the order the kernel's copies had before.

## etc/

What glibc's NSS, dynamic loader and resolver, GLib and fontconfig read at
process start (Docs/Others/TODO_Chromium_LinuxABI.md §9.2). Keeping them
present, even with fixed content, keeps glibc off its "empty environment"
code paths.

| File | Notes |
|---|---|
| `nsswitch.conf` | every database from `files`; hosts also from `dns` |
| `ld.so.conf` | Debian multiarch layout, where `Vendor/LinuxRuntime` stages the `.so` closure |
| `machine-id` | read by dbus / GLib; a fixed value is fine for a single-image OS (32 hex digits + newline, machine-id(5)) |
| `passwd`, `group` | `root`, the desktop account `implus` (uid/gid 1000; HOME `/tmp`, matching the `HOME=/tmp` every Linux program gets) and `nobody` |
| `host.conf`, `gai.conf` | prefer IPv4: ImplusOS has no IPv6 stack |
| `shells` | `/bin/sh`, `/bin/dash` |
| `os-release` | `ID=implusos` |
| `localtime` | a byte copy of IANA `Etc/UTC` (TZif, 114 bytes). A *malformed* TZif crashes glibc's `tzset` parser, so it must stay byte-exact |
| `hosts` | `localhost`, and `implusos` on QEMU user networking's guest address (10.0.2.15); the DHCP client rewrites it with the leased address |
| `resolv.conf` | QEMU user networking's DNS forwarder (10.0.2.3); the DHCP client rewrites it with the lease's server. glibc and I_libc's resolver both read it |
| `fonts/fonts.conf` | minimal fontconfig configuration: `/usr/share/fonts`, cache in `/tmp/fontconfig`, and Noto Sans JP appended to the generic families so Japanese text has a glyph source. The DTD reference is a URN on purpose: fontconfig treats a missing DTD as a warning |
