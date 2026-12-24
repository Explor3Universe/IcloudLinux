Name:           linuxicloud
Version:        1.0.0
Release:        1%{?dist}
Summary:        iCloud Drive as a folder, a window and a Plasma widget

License:        GPL-3.0-or-later
URL:            https://github.com/Explor3Universe/IcloudLinux
Source0:        %{url}/archive/v%{version}/%{name}-%{version}.tar.gz

# The sign-in window needs Qt WebEngine
ExclusiveArch:  %{qt6_qtwebengine_arches}

BuildRequires:  cmake >= 3.24
BuildRequires:  desktop-file-utils
BuildRequires:  extra-cmake-modules
BuildRequires:  gcc-c++
BuildRequires:  gettext
BuildRequires:  kf6-rpm-macros
BuildRequires:  libappstream-glib
BuildRequires:  ninja-build
BuildRequires:  qt6-rpm-macros
BuildRequires:  systemd-rpm-macros
BuildRequires:  cmake(KF6I18n)
BuildRequires:  cmake(KF6Kirigami)
BuildRequires:  cmake(Qt6DBus)
BuildRequires:  cmake(Qt6Quick)
BuildRequires:  cmake(Qt6WebEngineWidgets)
BuildRequires:  pkgconfig(fuse3) >= 3.12
BuildRequires:  pkgconfig(libcurl) >= 8.16
BuildRequires:  pkgconfig(libsecret-1)

Requires:       fuse3
Requires:       hicolor-icon-theme
Requires:       kf6-kirigami%{?_isa}
Requires:       kf6-qqc2-desktop-style%{?_isa}

%description
Your iCloud Drive on the desktop. It appears as a folder that every program can
use, and files are fetched when they are opened: nothing is copied to the
computer in advance. A window shows the files, the recently deleted ones and
the storage. Signing in happens on Apple's own page.

This is an independent project, not made or supported by Apple.

%package        plasmoid
Summary:        iCloud Drive widget for KDE Plasma
BuildArch:      noarch
Requires:       %{name} = %{version}-%{release}
Requires:       plasma-workspace >= 6

%description    plasmoid
A widget for the system tray of KDE Plasma with the recent files, the uploads
and the storage of your iCloud Drive.

%prep
%autosetup -n %{name}-%{version}

%build
%cmake_kf6 -G Ninja -DBUILD_TESTING=OFF
%cmake_build

%install
%cmake_install
%find_lang %{name}

%check
desktop-file-validate %{buildroot}%{_datadir}/applications/*.desktop
appstream-util validate-relax --nonet %{buildroot}%{_metainfodir}/*.metainfo.xml

%post
%systemd_user_post linuxicloud-daemon.service

%preun
%systemd_user_preun linuxicloud-daemon.service

%postun
%systemd_user_postun_with_restart linuxicloud-daemon.service

%files -f %{name}.lang
%license LICENSE
%doc README.md
%{_bindir}/linuxicloud
%{_bindir}/linuxicloud-daemon
%{_libexecdir}/linuxicloud-login
%dir %{_qt6_qmldir}/io
%dir %{_qt6_qmldir}/io/github
%dir %{_qt6_qmldir}/io/github/explor3universe
%{_qt6_qmldir}/io/github/explor3universe/linuxicloud/
%{_datadir}/applications/io.github.Explor3Universe.LinuxIcloud.desktop
%{_datadir}/dbus-1/services/io.github.Explor3Universe.LinuxIcloud.service
%{_datadir}/icons/hicolor/scalable/apps/io.github.Explor3Universe.LinuxIcloud.svg
%{_metainfodir}/io.github.Explor3Universe.LinuxIcloud.metainfo.xml
%{_userunitdir}/linuxicloud-daemon.service

%files plasmoid
%{_datadir}/plasma/plasmoids/io.github.Explor3Universe.LinuxIcloud/

%changelog
* Wed Dec 23 2026 Nikita Sizikov <nixs.code@gmail.com> - 1.0.0-1
- Rewritten: native client, on-demand folder, app window and new widget
