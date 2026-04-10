Name:           linuxicloud
Version:        0.1.0
Release:        1%{?dist}
Summary:        iCloud Drive daemon for Linux

License:        GPL-3.0-or-later
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  cmake >= 3.20
BuildRequires:  gcc-c++
BuildRequires:  qt6-qtbase-devel
BuildRequires:  fuse3-devel
BuildRequires:  sqlite-devel
BuildRequires:  pkgconfig
BuildRequires:  systemd-rpm-macros

Requires:       fuse3
Requires:       python3
Requires:       python3-pip

%description
LinuxICloud is a native C++ daemon that mounts iCloud Drive as a local
FUSE filesystem on Linux. Exposes sync status and control over D-Bus.

%package        plasmoid
Summary:        KDE Plasma 6 system tray widget for LinuxICloud
Requires:       %{name} = %{version}-%{release}

%description    plasmoid
KDE Plasma 6 system tray widget for LinuxICloud. Shows iCloud Drive
sync status, storage usage, recent changes, and provides control.

%prep
%autosetup -n %{name}-%{version}

%build
%cmake
%cmake_build

%install
%cmake_install

%post
%systemd_user_post linuxicloud-daemon.service

%preun
%systemd_user_preun linuxicloud-daemon.service

%postun
%systemd_user_postun_with_restart linuxicloud-daemon.service

%files
%{_bindir}/linuxicloud-daemon
%{_libexecdir}/linuxicloud/icloud_helper.py
%{_datadir}/dbus-1/services/me.linuxicloud.service
%{_userunitdir}/linuxicloud-daemon.service
%{_userpresetdir}/90-linuxicloud.preset

%files plasmoid
%{_datadir}/plasma/plasmoids/me.linuxicloud.plasmoid/
