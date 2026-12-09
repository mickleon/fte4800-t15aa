Name: fte4800-t15aa-trial
Version: 0.2
Release: alt1
Summary: Isolated FocalTech FT9368 trial for the TECNO MEGABOOK T15AA
License: LGPL-2.1-or-later
Group: System/Configuration/Hardware
Url: https://fprint.freedesktop.org/
Source0: %name-%version.tar.xz
ExclusiveArch: x86_64

BuildRequires: gcc-c++
BuildRequires: meson
BuildRequires: ninja-build
BuildRequires: pkg-config
BuildRequires: glib2-devel
BuildRequires: libgusb-devel
BuildRequires: libgudev-devel
BuildRequires: libpixman-devel
BuildRequires: libssl-devel
Requires: fprintd >= 1.94.5
Requires: fprintd-clients
Requires: dbus
Requires: polkit
Requires: systemd
Requires: kmod
Requires: util-linux

# This DSO is intentionally private. Never satisfy another package's libfprint requirement.
%add_findprov_skiplist %_libdir/fte4800-t15aa/*

%description
Experimental userspace FTE4800/FT9368 transport and BRISK matcher for the
TECNO MEGABOOK T15AA. Uses the kernel's stock spidev; no kernel module is built.
Ships a private libfprint, an isolated trial and explicit system integration.
Installation does not replace libfprint, activate the system fprintd, add
udev rules, or modify PAM. Trial templates are temporary; only the control
command can enable the system fprintd drop-in.

%prep
%setup -q

%build
meson setup _build -Ddrivers=t15aa-system -Dintrospection=false \
    -Ddoc=false -Dinstalled-tests=false -Dudev_rules=disabled -Dudev_hwdb=disabled
meson compile -C _build fte4800-quality-test

%install
install -d %buildroot%_libdir/fte4800-t15aa
install -m0755 _build/libfprint/libfprint-2.so.2.0.0 %buildroot%_libdir/fte4800-t15aa/
ln -s libfprint-2.so.2.0.0 %buildroot%_libdir/fte4800-t15aa/libfprint-2.so.2
install -Dm0755 packaging/fte4800-fprintd-test %buildroot%_sbindir/fte4800-fprintd-test
install -Dm0755 packaging/fte4800-fprintd-control %buildroot%_sbindir/fte4800-fprintd-control
install -Dm0755 packaging/bind-spidev %buildroot%_libexecdir/fte4800-t15aa/bind-spidev
install -Dm0644 packaging/fte4800-t15aa-spidev.service %buildroot%_unitdir/fte4800-t15aa-spidev.service
install -Dm0644 packaging/80-fte4800-t15aa.conf %buildroot%_datadir/fte4800-t15aa/80-fte4800-t15aa.conf
install -Dm0644 libfprint/drivers/fte4800-brisk-upstream/COPYING %buildroot%_docdir/%name/BRISK-COPYING
install -Dm0644 libfprint/drivers/fte4800-brisk-upstream/libfprint/drivers/fte3600/sam7-brisk/UPSTREAM.json %buildroot%_docdir/%name/BRISK-UPSTREAM.json

%preun
link=/etc/systemd/system/fprintd.service.d/80-fte4800-t15aa.conf
if [ "$1" = 0 ] && [ "$(readlink "$link" 2>/dev/null || :)" = "%_datadir/fte4800-t15aa/80-fte4800-t15aa.conf" ]; then
    if [ -d /run/systemd/system ]; then
        %_sbindir/fte4800-fprintd-control disable || exit 1
    else
        rm -- "$link"
    fi
fi

%files
%doc COPYING README-T15AA.md
%dir %_libdir/fte4800-t15aa
%_libdir/fte4800-t15aa/libfprint-2.so.2*
%_sbindir/fte4800-fprintd-test
%_sbindir/fte4800-fprintd-control
%dir %_libexecdir/fte4800-t15aa
%_libexecdir/fte4800-t15aa/bind-spidev
%_unitdir/fte4800-t15aa-spidev.service
%dir %_datadir/fte4800-t15aa
%_datadir/fte4800-t15aa/80-fte4800-t15aa.conf
%dir %_docdir/%name
%_docdir/%name/BRISK-COPYING
%_docdir/%name/BRISK-UPSTREAM.json

%changelog
* Thu Dec 10 2026 FTE4800 local build <local@localhost> 0.2-alt1
- Add disabled-by-default system fprintd integration; keep PAM untouched.
- Keep the upstream default driver set in the private library.

* Thu Dec 10 2026 FTE4800 local build <local@localhost> 0.1-alt1
- Add the local BRISK driver and isolated trial for ALT Linux.
