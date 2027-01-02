# Building and installing

Two scripts in `packaging/`: `build-libfprint.sh` builds libfprint with the
driver, `setup-fprintd.sh` makes the system's fprintd use that build. Nothing
is installed over distribution files; fprintd loads the library from the
build directory (on SELinux systems from a copy, see below).

## `build-libfprint.sh`

```
packaging/build-libfprint.sh [--ref <tag|branch>] [--install-deps] [--no-update] [--clean]
```

Run as a normal user (sudo is only used with `--install-deps`); root works
too, e.g. in a container.

1. **Dependencies.** Detects the distribution family from `/etc/os-release`
   (`ID`/`ID_LIKE`) and checks:

   | Needed | Debian / Ubuntu / Mint | RHEL / Fedora / Alma / Rocky | Arch |
   |---|---|---|---|
   | git, meson ≥ the version libfprint asks for, ninja, C and C++ compiler (libfprint's meson project enables C++), pkg-config, python3 | `git meson ninja-build build-essential pkg-config python3` | `git meson ninja-build gcc gcc-c++ pkgconf-pkg-config python3` | `git meson ninja base-devel pkgconf python` |
   | glib-2.0, gio-unix-2.0, gobject-2.0, gmodule-2.0, and `glib-mkenums` | `libglib2.0-dev` | `glib2-devel` | `glib2 glib2-devel` |
   | gusb | `libgusb-dev` | `libgusb-devel` (RHEL 9/10 clones: CRB repository, like meson, ninja-build and gobject-introspection-devel) | `libgusb` |
   | OpenSSL ≥ 3.0 | `libssl-dev` | `openssl-devel` | `openssl` |
   | gobject-introspection (`g-ir-scanner`, `.pc`) | `gobject-introspection libgirepository1.0-dev` | `gobject-introspection-devel` | `gobject-introspection` |

   Missing items are listed with the exact `apt-get`, `dnf` or `pacman`
   command, or installed with `--install-deps`. On Arch, `--install-deps` runs
   `pacman -S --needed --noconfirm` for the missing packages only; it never
   syncs the package database (`pacman -Sy` alone is a partial upgrade). If
   pacman cannot find a package, update the system with `sudo pacman -Syu`
   first. Introspection is required because some libfprint versions fail to configure
   without it.
2. **libfprint.** Clones `https://gitlab.freedesktop.org/libfprint/libfprint.git`
   into `build/libfprint` and checks out the latest release tag (`v*`), or
   `--ref` (a tag or branch, e.g. `master`). `--no-update` keeps the checkout
   as it is.
3. **Driver.** Copies `drivers/validity-0088/*.c *.h` into the checkout,
   resets libfprint's two meson files and registers the driver: all `.c`
   files in `driver_sources` of `libfprint/meson.build`, and the OpenSSL
   helper in the root `meson.build` — `drivers_info` (libfprint ≥ 1.94.100)
   or `driver_helper_mapping` (older). With GObject introspection older than
   1.70 (e.g. Rocky/RHEL 9: 1.68), which does not know the `(getter)`
   annotation libfprint uses, it also makes libfprint's introspection
   warnings non-fatal (`fatal_warnings: false`); otherwise libfprint itself
   does not build there.
4. **Build** into `build/libfprint/builddir` with
   `-Ddrivers=validity_0088 -Ddoc=false -Dgtk-examples=false -Dinstalled-tests=false -Dudev_rules=disabled -Dudev_hwdb=disabled`,
   and check that the library contains the driver. The build directory is
   recreated when the libfprint version changes or with `--clean`.

Logs: `build/meson-setup.log`, `build/meson-compile.log`. `build/` is
git-ignored. Tested with v1.94.100, v1.94.10 and master (2026-10).

### Arch

To install by hand instead of with `--install-deps`: everything the script
may install, plus `fprintd` for the service that `setup-fprintd.sh`
configures (tested with fprintd 1.94.5):

```bash
sudo pacman -S --needed base-devel git meson ninja python glib2 glib2-devel libgusb openssl gobject-introspection fprintd
```

### Other distributions

The script detects the Debian, RHEL and Arch families. Elsewhere, install the
same tools and libraries yourself, then run it (it only checks what is
present).

## Building by hand

What the script does, step by step, in any libfprint checkout:

1. Clone libfprint: `git clone https://gitlab.freedesktop.org/libfprint/libfprint.git`
2. Put the driver into it, as a copy or a symlink (with a symlink, a rebuild
   always uses what this repository has checked out):

   ```bash
   cp -r drivers/validity-0088 libfprint/libfprint/drivers/
   # or: ln -s "$PWD/drivers/validity-0088" libfprint/libfprint/drivers/validity-0088
   ```
3. Register it in libfprint's meson files (both snippets are also in
   `drivers/validity-0088/meson-fragment.txt`):
   - `libfprint/libfprint/meson.build`, dictionary `driver_sources`: add
     `'validity_0088' : files(...)` (or `[ ... ]`) listing every `.c` file of
     `drivers/validity-0088/` as `'drivers/validity-0088/<file>.c'`.
   - `libfprint/meson.build` (project root): in `drivers_info` add
     `'validity_0088' : { 'helper': ['openssl'] },` — older trees have a
     `driver_helper_mapping` dictionary instead: `'validity_0088' : [ 'openssl' ],`.

   The key must be `validity_0088` (underscore): meson pastes it into a C
   identifier in the generated `fpi-drivers.c`. Directory and files stay
   `validity-0088`.
4. Build:

   ```bash
   cd libfprint
   meson setup builddir -Ddrivers=validity_0088 -Ddoc=false
   meson compile -C builddir
   ```

   The result is `builddir/libfprint/libfprint-2.so.2`.
5. Try it without installing (finger menu: 6 = right index; the examples keep
   their prints in `test-storage.variant` in the current directory):

   ```bash
   LD_LIBRARY_PATH=$PWD/builddir/libfprint ./builddir/examples/enroll
   LD_LIBRARY_PATH=$PWD/builddir/libfprint ./builddir/examples/verify
   ```

## `setup-fprintd.sh`

Run as root (`sudo`), from a normal terminal — sandboxed shells that set the
"no new privileges" flag cannot use sudo.

| Command | Effect |
|---|---|
| `<builddir>` | Write `fprintd.service.d/override.conf`: bind-mount the build's library directory to `/run/libfprint-validity-0088` and point `LD_LIBRARY_PATH` at it; `RequiresMountsFor=` the build directory. Keeps a `.bak` copy of an existing drop-in, restarts fprintd and checks that it mapped the library from the build. Symlinked paths are resolved. |
| `--status` | Library in use, encryption on/off, key source, number of encrypted and unencrypted prints of this driver |
| `--encrypt-prints` | Store the print key as systemd credential `/etc/validity0088/print-key.cred` (host+tpm2 when the TPM is usable, else host; no PCR binding), importing an existing `print-key` file; helper unit `validity0088-print-key.service` decrypts it into `/run/validity0088` (mode 700), drop-in `validity0088-print-key.conf` makes fprintd pull in the helper and `LoadCredential=` the key. Moves a credential from the earlier location `/etc/credstore.encrypted/` |
| `--drop-file-key` | Delete the `print-key` file once the credential holds the same key |
| `--encryption-off` / `--encryption-on` | Drop-in `validity0088-encryption.conf` with `VALIDITY0088_PRINT_ENCRYPTION=0` / remove it; encrypted prints stay readable while the key exists |
| `--delete-key [--yes]` | Delete credential, key file, helper unit and key drop-in after confirmation; encrypted prints become unreadable |
| `--remove` | Remove all drop-ins and the helper unit of this script; the credential is kept |

After rebuilding the library: `sudo systemctl restart fprintd`.

### SELinux systems (Fedora, RHEL)

The drop-in above does not work with SELinux enabled: `LD_LIBRARY_PATH` is
dropped when fprintd enters its confined domain (`fprintd_t`), which also
cannot read files labelled as home content. When `selinuxenabled` succeeds,
`<builddir>` instead copies the library to `/usr/local/lib64/validity-0088/`
(label `lib_t`) and bind-mounts the copy over `/usr/lib64/libfprint-2.so.2.0.0`
in the fprintd service only. The distro file is not changed and fprintd stays
confined. **After rebuilding, run the script on the build directory again**;
`--status` says when the copy is out of date. `--remove` deletes the copy. Do
not work around this by starting fprintd through `/usr/bin/env`: that runs it
unconfined.

### Without the script

`sudo systemctl edit fprintd.service` and add (real path of the build, no
symlinks):

```ini
[Unit]
RequiresMountsFor=/path/to/libfprint/builddir/libfprint

[Service]
Environment=LD_LIBRARY_PATH=/run/libfprint-validity-0088
BindReadOnlyPaths=/path/to/libfprint/builddir/libfprint:/run/libfprint-validity-0088
```

then `sudo systemctl daemon-reload && sudo systemctl restart fprintd`. For print
encryption with a systemd credential, use the script: it also writes the
key drop-in and the helper unit `validity0088-print-key.service`.

### Why it is done this way

- **`ProtectHome=yes`** in fprintd's unit hides `/home` from the service, so
  the library directory is bind-mounted to a path under `/run`
  (`BindReadOnlyPaths=`).
- **`RequiresMountsFor=`** makes fprintd wait at boot for the disk that holds
  the build.
- **A helper unit decrypts the print key**, not fprintd: systemd fails a
  unit whose credential cannot be decrypted (status 243/CREDENTIALS, tested
  with systemd 255), so a cleared TPM would otherwise stop fprintd for every
  reader. Now only `validity0088-print-key.service` fails and fprintd starts
  without the key. fprintd's unit also needs no access to the TPM. Details
  and recovery: [print-encryption.md](print-encryption.md#recovery).

## Storage under fprintd

`/var/lib/fprint/validity-0088-pairing/` (fprintd's `StateDirectory`) holds
the pairing data, `calibration.bin` and, without a credential, `print-key`.
It is separate from the examples' `~/.local/share/libfprint/verimark-06cb-0088/`,
so fprintd calibrates once on its first enroll or verify. Prints:
`/var/lib/fprint/<user>/validity-0088/<device id>/<finger>`.

fprintd cannot read the examples' directory (`ProtectHome=yes` hides home),
so its first enroll runs the pairing ceremony again even when the examples
have already paired this key. Copy that pairing into fprintd's storage
instead. `~` below is the user who ran the examples:

```bash
sudo systemctl stop fprintd
sudo install -d -m 700 /var/lib/fprint/validity-0088-pairing
sudo cp -a ~/.local/share/libfprint/verimark-06cb-0088/. /var/lib/fprint/validity-0088-pairing/
sudo chown -R root:root /var/lib/fprint/validity-0088-pairing
sudo systemctl restart fprintd
```

The copy includes `cert-blob`, `host-key.pem`, `device-ecdh-pubkey.bin` and,
when the examples calibrated, `calibration.bin`.

Without systemd (OpenRC, runit …) the driver uses root's
`~/.local/share/libfprint/verimark-06cb-0088/` and the `print-key` file;
`setup-fprintd.sh` itself needs systemd.

## PAM

**Debian / Ubuntu / Mint:** `sudo pam-auth-update --enable fprintd`.

**Arch** (by hand). First open a second TTY (Ctrl+Alt+F3) and log
in there, so you have a way back if something goes wrong. Then:

```bash
sudo cp /etc/pam.d/system-auth /etc/pam.d/system-auth.bak
sudo $EDITOR /etc/pam.d/system-auth
```

and add one line at the very top of the `auth` section, before
`auth required pam_unix.so`:

```
auth       sufficient pam_fprintd.so
```

This covers the login manager (e.g. SDDM, Plasma Login Manager) and the
screen locker. For `sudo`, add the same line at the top of `/etc/pam.d/sudo`.

With `sufficient`, a fingerprint that is not recognised or not available
falls back to the password, so you cannot lock yourself out as long as the
password works.

## udev

`packaging/70-vmark.rules` gives the logged-in user access to the device
(`uaccess`), for running the libfprint examples without sudo. fprintd does
not need it.
