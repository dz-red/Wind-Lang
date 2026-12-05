Name:           wind-lang
Version:        2.0.0
Release:        2%{?dist}
Summary:        Compiler for the Wind programming language
License:        GPL-3.0-only AND MIT
URL:            https://github.com/dz-red/Wind-Lang
Source0:        %{url}/releases/download/v%{version}/wind-%{version}-source.tar.gz
Source1:        wind-file-types.tar.gz
ExclusiveArch:  x86_64
BuildRequires:  gcc
BuildRequires:  make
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
then emits native executables. The package includes the Hosted runtime,
WGC, example C bindings and the Wind Output and Runtime Exception.

%prep
printf '%%s  %%s\n' f48291ada6169bbac5e27b901e79da1c6a00c9649edb20d29cd68b0555bb109f '%{SOURCE0}' | sha256sum -c -
printf '%%s  %%s\n' 9b418ac935fb318e585ab7b1dd1598592e7c0ba3d66dd304acf6786ca77dc454 '%{SOURCE1}' | sha256sum -c -
%autosetup -n wind-source -a 1

%build
%make_build CFLAGS="%{optflags} -Isrc -MMD -MP" LDFLAGS="%{?build_ldflags}"

%install
%make_install PREFIX=%{_prefix} UPDATE_DESKTOP_CACHES=no
%make_install -C wind-file-types PREFIX=%{_prefix}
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
%{_datadir}/wind/
%{_docdir}/wind/
%{_datadir}/mime/packages/wind-lang.xml
%{_datadir}/icons/hicolor/*/mimetypes/text-x-wind*.png
%dir %{_datadir}/licenses/wind
%license %{_datadir}/licenses/wind/*

%changelog
* Sat Dec 05 2026 Wind project <dz-red@users.noreply.github.com> - 2.0.0-2
- Install MIME definitions and document icons for Wind and WindBind.

* Thu Dec 03 2026 Wind project <dz-red@users.noreply.github.com> - 2.0.0-1
- Package the stable upstream release.
