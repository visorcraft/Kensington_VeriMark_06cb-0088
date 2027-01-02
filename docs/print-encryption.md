# Encrypted fingerprint templates — design note

Status: implemented. Driver part in `validity-printkey.c` (format 2, key
lookup, key file creation, failure messages), fprintd part in
`packaging/setup-fprintd.sh --encrypt-prints` / `--drop-file-key`.

## Goal

Stored prints of the validity-0088 driver should not be readable or usable
when someone gets a copy of the files (stolen or copied disk, backup, another
OS on the same machine reading the Linux partition). Prints already enrolled
keep working.

Non-goals: protection against root on the running system (root can always
read the key from the service, or simply use the sensor), and encrypting
fprintd's metadata (user name, finger, enroll date), which fprintd writes
itself.

## Where encryption can happen

fprintd, not the driver, stores the print files
(`/var/lib/fprint/<user>/validity-0088/<device-id>/<finger>`). It serialises
the whole `FpPrint`; the driver only controls the `fpi-data` value inside it.
So the driver encrypts exactly that value: the SIFT keypoints of the 10 taps.
This works the same for fprintd and for the libfprint examples, and needs no
fprintd change.

What a template is: up to 250 keypoints (position + 128-value gradient
histogram) per tap, no image. Turning that back into a usable fingerprint is
hard but not proven impossible, which is why it is worth encrypting.

## Print format

Today (format 1, plaintext):

    fpi-data = (u aay)    u = 1, aay = one serialised keypoint set per tap

New (format 2, encrypted):

    fpi-data = (u ay ay ay)
      u   = 2
      ay  = key id: first 8 bytes of SHA-256("validity-0088 print key" || key)
      ay  = nonce: 12 random bytes, new for every print
      ay  = AES-256-GCM ciphertext of the GVariant-serialised format-1 `aay`,
            followed by the 16-byte tag

    AAD = "validity-0088 print v2" || key id || device id of the print

- AES-256-GCM through OpenSSL EVP, which the driver already links.
- The key id lets the driver pick the right key and report a clear error when
  it is missing ("print encrypted with key 1a2b…; key not available").
- The device id in the AAD stops a template from being moved to a print of
  another sensor. Not included on purpose: user name and finger. They would
  stop swapping templates between users, but break a print when an account is
  renamed, and swapping needs write access to fprintd's files (= root) anyway.

Reading: format 2 is decrypted, then handled exactly like format 1. Format 1
and the legacy raw-scan `aay` prints keep working unchanged; they stay
plaintext until the finger is enrolled again (libfprint has no way for the
driver to rewrite a stored print during verify).

## Where the key comes from

One 32-byte random key per installation. The driver looks in this order:

1. `$CREDENTIALS_DIRECTORY/validity0088-print-key` — the key from the systemd
   credential (fprintd setup, below).
2. `print-key` in the driver's storage directory
   (`/var/lib/fprint/validity-0088-pairing/` under fprintd,
   `~/.local/share/libfprint/verimark-06cb-0088/` for the examples), mode 600.

For decryption every available key is tried by key id, so prints made with
the file key keep working after a credential is set up. New prints are
encrypted with the first key found.

When no key exists at enroll time, the driver creates the `print-key` file
(32 bytes from the OS random generator, mode 600), so new prints are
encrypted. If that file cannot be created, the print is stored unencrypted
with a warning rather than failing the enrollment. This needs no systemd:
on other init systems fprintd's storage directory is root's
`~/.local/share/libfprint/verimark-06cb-0088/`, and the key file lives there
next to the pairing data. `VALIDITY0088_PRINT_ENCRYPTION=0` turns encryption of new prints
off (reading encrypted ones still works if the key is there).

The file key alone only protects copies of the print files made without the
storage directory (for example a backup of `/var/lib/fprint/<user>` only). The
credential is the real protection.

## fprintd: the key as a systemd credential

`setup-fprintd.sh --encrypt-prints`:

1. If `/etc/validity0088/print-key.cred` already exists, reuse it (it must
   decrypt to 32 bytes; a credential that cannot be decrypted is never
   replaced). Otherwise, if `/var/lib/fprint/validity-0088-pairing/print-key`
   exists, encrypt that key (so existing encrypted prints stay readable),
   else a new random one. The key goes through a pipe only, never a new
   plaintext file on disk:

       head -c 32 /dev/urandom |
         systemd-creds encrypt --name=validity0088-print-key \
           --with-key=host+tpm2 --tpm2-pcrs= - \
           /etc/validity0088/print-key.cred

   `--with-key=host` instead when `systemd-creds has-tpm2` does not report
   full TPM support (needs the `libtss2` libraries). The new credential is
   decrypted once and compared before it replaces anything. The directory is
   mode 700, the file 600.
2. Install the helper unit `/etc/systemd/system/validity0088-print-key.service`:

       [Unit]
       Before=fprintd.service
       [Service]
       Type=oneshot
       RemainAfterExit=yes
       UMask=0077
       RuntimeDirectory=validity0088
       RuntimeDirectoryMode=0700
       ExecStart=/usr/bin/systemd-creds decrypt --name=validity0088-print-key \
           /etc/validity0088/print-key.cred /run/validity0088/print-key

3. Write the fprintd drop-in `fprintd.service.d/validity0088-print-key.conf`:
   `Wants=` and `After=validity0088-print-key.service`,
   `LoadCredential=validity0088-print-key:/run/validity0088/print-key`, which
   passes the decrypted key to fprintd (`/run/credentials/fprintd.service/`),
   and `SetCredential=validity0088-print-key:unavailable`. The last one is the
   fallback when the helper failed: systemd does not start a unit whose
   `LoadCredential=` file is missing, unless `SetCredential=` gives a default.
   The driver ignores the fallback (not a 32-byte key) with a warning in the log.
4. Restart the helper and fprintd, and check that the helper produced the key
   and fprintd received it.

The helper is not enabled; fprintd pulls it in (`Wants=`) whenever it starts,
including D-Bus activation after boot. It runs once per boot.

**Why a helper unit.** systemd fails a unit whose credential cannot be
decrypted (exit 243/CREDENTIALS, see the table below). If fprintd imported the
encrypted credential itself, a cleared TPM would stop fprintd for every
fingerprint reader. With the helper only the helper fails; fprintd starts
without the key, other readers and unencrypted prints keep working, and
encrypted prints report "key not available". Two side effects: fprintd's unit
needs no access to the TPM (its device policy only lists the fingerprint
device classes, so importing the encrypted credential directly also needed
`DeviceAllow=/dev/tpmrm0 rw`), and the decrypted key sits in
`/run/validity0088` (RAM, mode 700, root only) until reboot or until the
helper is stopped; systemd then removes the directory. That copy is what
fprintd would hold in memory anyway; the protection is against copies of the
disk, not against root. The directory belongs to this helper alone: the shared
`/run/credstore` would offer the key to every unit that imports credentials by
name.

**Earlier setups** (before the helper unit) kept the credential at
`/etc/credstore.encrypted/validity0088-print-key`, which fprintd imported
directly. `--encrypt-prints` moves it to `/etc/validity0088/print-key.cred`
(same `--name`, so the key and the prints stay the same) and rewrites the
drop-in. If both locations
hold a credential with different keys, the script stops and changes nothing.

`--drop-file-key` then deletes the old `print-key` file, but only if the
credential decrypts to exactly the same key.

Turning encryption off and on: `--encryption-off` writes a drop-in
(`validity0088-encryption.conf`) with `VALIDITY0088_PRINT_ENCRYPTION=0`, so
new prints are stored unencrypted; encrypted prints stay readable while
their key exists. `--encryption-on` removes that drop-in. Only
`--delete-key` (with confirmation) removes the key (credential, key file,
helper unit and the decrypted copy), and with it access to the encrypted
prints. `--status` shows the configuration and counts encrypted
and unencrypted prints of this driver in `/var/lib/fprint`. `--remove` removes the drop-ins
and the helper unit and keeps the credential file, so removing them never
makes prints unreadable.

Why these choices:

- **No PCR binding (`--tpm2-pcrs=` empty).** systemd 255 binds to PCR 7 by
  default. PCR 7 changes with Secure Boot settings, firmware updates and the
  Secure Boot database updates Windows Update installs. A key bound to it
  would stop decrypting after such an update, and fprintd could no longer read
  any print. Without PCRs the key is still bound to this TPM chip.
- **host+tpm2**: decryption needs both systemd's host key on this disk and
  this TPM. A copied disk or backup alone is not enough, and neither is the
  TPM alone.
- **The TPM is not modified.** `systemd-creds` seals the key with the TPM's
  storage key — the one at the standard handle `0x81000001` that Windows
  uses too, or, if none is stored there, a key derived from the TPM's seed
  with the standard template (systemd's `systemd-tpm2-setup` may store it at
  that handle; it only adds, never replaces) — and keeps the sealed result
  in the credential file. It never clears the TPM, changes its owner
  password or touches BitLocker data. A dual-boot Windows is not affected.
  Only clearing the TPM (firmware setup, `tpm.msc`, `tpm2_clear`) would make
  the credential undecryptable.

What it does not protect against: an administrator of another OS on the same
machine who can read the Linux partition (host key) and use the TPM. PCR
binding would stop that, at the price above.

## Failure behaviour

| Situation | Result |
|---|---|
| Print is format 2, its key is not available | verify/identify: `FP_DEVICE_ERROR_DATA_INVALID`, "print encrypted with key …, key not available; restore the key or enroll again". Identify skips that print and continues with the others. |
| Key present, GCM tag check fails | same error, "print damaged or encrypted with another key". |
| Credential configured but missing | the helper unit fails, fprintd starts without the key (tested); the driver falls back to the key file, encrypted prints without a matching key give the error above. |
| Credential configured but undecryptable (TPM cleared, file damaged) | the same: only the helper unit fails (tested), fprintd and other readers keep working, encrypted prints give the error above. `--status` shows "key NOT available"; see *Recovery*. |
| The same, then a finger is enrolled | the driver finds no usable key and creates a new **plain** `print-key` file (or uses the one that is there). `--status` warns about this while the credential cannot be decrypted. |
| No key anywhere at enroll | `print-key` file created, print encrypted. |
| No key, and the file cannot be created (storage not writable, disk full) | print stored **unencrypted** (format 1) with a warning; enrolling the finger again later encrypts it. |
| `print-key` exists but is not a valid key (wrong size, unreadable) | enroll fails; the file is never replaced, so prints made with the real key are not lost. |
| `VALIDITY0088_PRINT_ENCRYPTION=0` | new prints in format 1 (plaintext). |

Nothing is ever deleted automatically.

## Credential behaviour of systemd 255 (tested 2026-10-20)

Transient units (`systemd-run`) on this machine, systemd 255, TPM with
`libtss2`, credential sealed `host+tpm2` without PCRs, units without a device
policy:

| Credential | `ImportCredential=` | `LoadCredentialEncrypted=` (name only) |
|---|---|---|
| valid | starts, 32 B credential | starts, 32 B credential |
| missing | starts, no credential | starts, no credential |
| corrupt / undecryptable | **unit fails, exit 243** | **unit fails, exit 243** |

The first setup imported the encrypted credential into fprintd, which then
also needed `DeviceAllow=/dev/tpmrm0 rw` (fprintd's device policy blocked the
TPM: "Operation not permitted", exit 243) and stopped fprintd whenever the
credential could not be decrypted. The helper unit was tested the same way
before it replaced that setup: valid credential → the consumer unit got the
32-byte key, the plaintext copy was mode 600 in a mode-700 directory; missing
or corrupt credential → the helper failed, the consumer unit still started,
without the key.

fprintd first imported the decrypted key from the shared `/run/credstore`. Now
it loads it from the helper's own directory. Tested with systemd 255
(2027-01-02, host key only, no TPM):

| Key file of the helper | `LoadCredential=` alone | with `SetCredential=…:unavailable` |
|---|---|---|
| present | starts, 32 B credential | starts, 32 B credential |
| missing (helper failed) | **unit fails, exit 243** | starts, credential is the text `unavailable` |

## Recovery

When the credential can no longer be decrypted (TPM cleared in the firmware
setup, by Windows "Clear TPM" or by some firmware updates), fprintd still
starts, but prints encrypted with that key no longer verify ("key not
available"), `--status` reports the credential as "CANNOT be decrypted" and
`journalctl -u validity0088-print-key` shows the failed decryption.

**Do not enroll right away if you still have a copy of the key**: without a
usable key the next enrollment creates a new, plain `print-key` file. Without
a copy, the prints are lost. To recover:

```bash
sudo mv /etc/validity0088/print-key.cred /etc/validity0088/print-key.cred.broken
fprintd-delete "$USER"
fprintd-enroll "$USER"
sudo packaging/setup-fprintd.sh --encrypt-prints
```

The new enrollment creates a new key file, which `--encrypt-prints` turns
into a new credential; run `--drop-file-key` after a successful verify.

With a setup from before the helper unit (credential in
`/etc/credstore.encrypted/`), fprintd itself does not start (status
`243/CREDENTIALS`): move `/etc/credstore.encrypted/validity0088-print-key`
away, run `sudo systemctl restart fprintd`, then continue as above.

## Code layout

- New `validity-printkey.c/.h`: key lookup (credential, file, creation), key
  id, `validity_print_encrypt (GVariant *aay, const gchar *device_id)` and
  `validity_print_decrypt (GVariant *fpi_data, …)`.
- `validity-match.c`: `validity_tpl_best_score()` accepts format 2 by calling
  the decrypt function first; enroll (`validity.c`, commit state) wraps the
  `aay` with the encrypt function.
- `meson-fragment.txt`, README, `CLAUDE.md`, `setup-fprintd.sh` updated.

## Tests

Offline (no sensor): encrypt/decrypt round trip; wrong key, flipped byte,
other device id must fail; format 1 and legacy prints still pass through.

On the sensor, with the libfprint examples: enroll (format 2 written,
`print-key` created) and verify; verify an old format-1 print; identify over a
gallery mixing format 1 and format 2; remove the key → clear error.

With fprintd (needs `sudo` in a normal terminal): `--encrypt-prints`, enroll,
verify, PAM login; then make the credential undecryptable to see that only the
helper fails.

## Decisions

Taken when the design was accepted (2026-10-20):

1. **New prints are always encrypted.** When no credential is set up, the
   driver creates the `print-key` file at the first enrollment, so
   encryption works without systemd and without running `--encrypt-prints`.
   `VALIDITY0088_PRINT_ENCRYPTION=0` (`--encryption-off`) turns it off.
2. **The AAD binds a template to its device id only**, not to the user name
   or finger: renaming an account must not break its prints, and swapping
   templates between users needs root anyway.
3. **No PCR binding.** The credential is bound to this TPM and this disk's
   host key, not to the boot state, so firmware, Secure Boot or Windows
   updates do not lock the prints. Accepted trade-off: another OS on the
   same machine with access to the Linux partition and the TPM could
   decrypt the key.
