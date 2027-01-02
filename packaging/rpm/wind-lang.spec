Name:           wind-lang
Version:        4.1.0
Release:        1%{?dist}
Summary:        Compiler for the Wind programming language
License:        GPL-3.0-only AND MIT
URL:            https://github.com/dz-red/Wind-Lang
Source0:        %{url}/releases/download/v%{version}/wind-%{version}-source.tar.gz
ExclusiveArch:  x86_64
BuildRequires:  gcc
BuildRequires:  make
BuildRequires:  pkgconfig(libcurl) pkgconfig(libcrypto) pkgconfig(libarchive) pkgconfig(libcjson)
Suggests:       bubblewrap
%if 0%{?suse_version}
BuildRequires:  clang
BuildRequires:  clang-devel
Suggests:       clang
Suggests:       gc-devel
%else
BuildRequires:  clang-devel
Suggests:       clang
Suggests:       clang-devel
Suggests:       gc-devel
%endif
Requires:       gcc
Requires:       glibc-devel
Requires:       shared-mime-info
Requires:       hicolor-icon-theme

%description
Wind checks Wind source code and translates it to C. A system C compiler
then builds the native program. The package includes the Hosted runtime,
WGC, the package manager and its Linux header reader.

%prep
printf '%%s  %%s\n' __WIND_SOURCE_SHA256__ '%{SOURCE0}' | sha256sum -c -
%autosetup -n wind-source

%build
%make_build wndpkg CFLAGS="%{optflags} -Isrc -MMD -MP" LDFLAGS="%{?build_ldflags}"

%install
%make_install PREFIX=%{_prefix} UPDATE_DESKTOP_CACHES=no
%if 0%{?suse_version}
install -d '%{buildroot}%{_docdir}'
mv '%{buildroot}%{_datadir}/doc/wind' '%{buildroot}%{_docdir}/wind'
%endif

%check
test "$(./wind --version)" = 'Wind %{version}'

%if ! 0%{?suse_version}
%postun
if [ "$1" -eq 0 ]; then
    PKGSYSTEM_ENABLE_FSYNC=0 %{_bindir}/update-mime-database %{_datadir}/mime
fi
%endif

%files
%{_bindir}/wind
%{_bindir}/wndpkg
%{_bindir}/wndpkg-clang
%{_datadir}/wind/
%{_docdir}/wind/
%{_datadir}/mime/packages/wind-lang.xml
%{_datadir}/icons/hicolor/*/mimetypes/text-x-wind.png
%dir %{_datadir}/licenses/wind
%license %{_datadir}/licenses/wind/*

%changelog
* Sat Jan 02 2027 Wind project <257367379+dz-red@users.noreply.github.com> - 4.1.0-1
- Fix resource channel cleanup, JSON arity checks and Hosted diagnostics.
* Sat Dec 26 2026 Wind project <dz-red@users.noreply.github.com> - 4.0.0-1
- Qualify V4 Native contracts and verify installed package snapshots.
* Thu Dec 10 2026 Wind project <dz-red@users.noreply.github.com> - 3.0.0-1
- Wind V3 grammar, shared semantic analysis and Hosted/Freestanding OOP.
* Sat Dec 05 2026 Wind project <dz-red@users.noreply.github.com> - 2.0.1-1
- Install MIME definitions and document icons for Wind and WindBind.

* Thu Dec 03 2026 Wind project <dz-red@users.noreply.github.com> - 2.0.0-1
- Package the stable upstream release.
