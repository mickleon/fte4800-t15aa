# FTE4800 on ALT Linux and Arch Linux

Fingerprint support for the **TECNO MEGABOOK T15AA** (FocalTech FT9368). Uses the stock `spidev` driver.

## Install

| Distribution | Runtime packages                                                                                                                                     |
| ------------ | ---------------------------------------------------------------------------------------------------------------------------------------------------- |
| ALT          | `fprintd`, `fprintd-clients`, `systemd`, `dbus`, `polkit`, `kmod`, `util-linux`, `glib2`, `libgio`, `libgudev`, `libgusb`, `libcrypto3`, `libpixman` |
| Arch         | `fprintd`, `systemd`, `dbus`, `polkit`, `kmod`, `util-linux`, `glib2`, `libgudev`, `libgusb`, `openssl`, `pixman`                                    |

```sh
tar -xJf fte4800-t15aa-x86_64.tar.xz
cd fte4800-t15aa-x86_64
./install.sh --check
sudo ./install.sh
```

## Choose a matcher

Installation activates neither matcher. For **BRISK** (open source):

```sh
sudo /usr/local/bin/fte4800-fprintd-control enable
```

For **FocalTech** (experimental), obtain and verify the proprietary DLL without building anything:

```sh
./install.sh --fetch-dll
sudo /usr/local/bin/fte4800-fprintd-control enable-vendor .work/vendor-trial/ftWbioEngineAdapter.dll
```

The DLL runs in a separate, unprivileged service without network or home-directory access. `fprintd` stores templates, not raw scans.

## Enroll and verify

```sh
fprintd-list "$USER"
fprintd-enroll -f right-index-finger "$USER"  # skip if already enrolled in this mode
fprintd-verify -f right-index-finger "$USER"
```

## Switch or remove

Run `sudo /usr/local/bin/fte4800-fprintd-control disable` before switching matchers. Then use `enable` for BRISK or `enable-vendor` for an already installed DLL. The matchers keep separate enrollments; switching does not delete them.

To delete an enrollment, run `fprintd-delete "$USER"` while that matcher is active. Uninstall with `sudo ./install.sh --uninstall` from the extracted archive. This does not delete enrollments.

## Building from source

From the source checkout on x86-64, run `bash install.sh --build` without `sudo` to produce `dist/fte4800-t15aa-x86_64.tar.xz`. This builds the archive but does not install it.

Build tools: a C and C++ compiler, Git, Meson, Ninja, pkg-config, binutils, Python 3, tar and xz. Headers are needed for GLib/GIO, GUsb, GUdev, pixman and OpenSSL. On ALT, these are provided by `glib2-devel`, `libgusb-devel`, `libgudev-devel`, `libpixman-devel` and `libssl-devel` (plus their dependencies). On Arch, use `glib2-devel`, `libgusb`, `libgudev`, `pixman` and `openssl`.

The build uses pinned libfprint and matcher sources, and runs the BRISK enrollment seed test. The archive includes `install.sh` and the built libraries and worker, but not the proprietary DLL. Before distributing a build, run `bash install.sh --check` against the archive on each target distribution.
