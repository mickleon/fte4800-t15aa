# FTE4800 on ALT Linux

A fingerprint driver for the **TECNO MEGABOOK T15AA** with a FocalTech FT9368 sensor. It uses the stock `spidev` driver and the BRISK fingerprint matcher. It does not use sensor interrupts and requires neither DKMS nor a module rebuild after kernel updates. Other laptop models have not been tested.

## Installation and testing

From the project directory, install the prebuilt RPM. Skip the installation command if version 0.2 is already installed. Run the isolated test with system integration disabled:

```sh
sudo rpm -Uvh dist/fte4800-t15aa-trial-0.2-alt1.x86_64.rpm
sudo fte4800-fprintd-test
```

The isolated test enrolls your right index finger, then checks that the enrolled finger matches and a different finger does not. The expected results are `enroll-completed`, `verify-match`, and `verify-no-match`. It leaves the system `fprintd` service and PAM configuration unchanged and deletes the test template on exit. Do not suspend the laptop during this test.

## System integration

```sh
sudo fte4800-fprintd-control enable
fprintd-list "$USER"
```

This makes the sensor available to the system `fprintd` service, including after a reboot, without enrolling a fingerprint. To enroll one, run `fprintd-enroll -f right-index-finger "$USER"`. To verify it, run `fprintd-verify -f right-index-finger "$USER"`.

The isolated test, system `fprintd` after reboot and `s2idle` suspend/resume were tested successfully on the T15AA.

**Disable integration:** `sudo fte4800-fprintd-control disable`. **Uninstall:** `sudo rpm -e fte4800-t15aa-trial`. Disabling integration does not delete enrolled fingerprints.

## Building and troubleshooting

Run `bash build-alt-rpm.sh` to build the RPM and SRPM in `dist/`. Build dependencies are listed in the [RPM spec file](packaging/fte4800-t15aa-trial.spec). To diagnose SPI access or suspend/resume, run `make check all`, then `bash probe.sh --check` or `sudo bash probe.sh --sleep-test` with system integration disabled.
