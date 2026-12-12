# FTE4800 on ALT Linux

Fingerprint support for the **TECNO MEGABOOK T15AA** (FocalTech FT9368). Uses the stock `spidev` driver; no DKMS or kernel rebuild is required.

## Install

From the project directory:

```sh
sudo rpm -Uvh dist/fte4800-t15aa-trial-0.2-alt5.x86_64.rpm
```

The package includes both matchers and activates neither on installation. Choose one:

**BRISK (open source):**

```sh
sudo fte4800-fprintd-control enable
```

**FocalTech (experimental):** The proprietary DLL is not bundled. Install `cabextract` and `bwrap` if needed, then run the download and checksum check without `sudo`:

```sh
bash build-vendor-trial.sh
sudo fte4800-fprintd-control enable-vendor .work/vendor-trial/ftWbioEngineAdapter.dll
```

The DLL runs in a separate, unprivileged service without network or home-directory access. `fprintd` stores templates, not raw scans.

## Enroll and verify

```sh
fprintd-list "$USER"
fprintd-enroll -f right-index-finger "$USER"  # skip if already enrolled in this mode
fprintd-verify -f right-index-finger "$USER"
```

Repeat verification with a different finger to check that it is rejected. If scans are often rejected for poor quality, wipe the sensor and try again with a dry finger. The package does not change PAM or Hyprlock settings.

## Switch or remove

Run `sudo fte4800-fprintd-control disable` before switching matchers. Then run `enable` for BRISK or `enable-vendor` for a previously installed DLL. Both modes keep separate enrollments; switching does not delete them.

To delete an enrollment, run `fprintd-delete "$USER"` while that matcher is active. To uninstall, run `sudo rpm -e fte4800-t15aa-trial`. A separately installed DLL remains at `/usr/lib/fte4800-t15aa/ftWbioEngineAdapter.dll` and can be removed manually.
