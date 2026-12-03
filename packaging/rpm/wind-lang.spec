Name:           wind-lang
Version:        2.0.0
Release:        1%{?dist}
Summary:        Compiler for the Wind programming language
License:        GPL-3.0-only AND MIT
URL:            https://github.com/dz-red/Wind-Lang
Source0:        %{url}/releases/download/v%{version}/wind-%{version}-source.tar.gz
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
Requires:       /usr/include/stdlib.h

%description
Wind checks Wind source code and translates it to C. A system C compiler
then emits native executables. The package includes the Hosted runtime,
WGC, example C bindings and the Wind Output and Runtime Exception.

%prep
printf '%%s  %%s\n' f48291ada6169bbac5e27b901e79da1c6a00c9649edb20d29cd68b0555bb109f '%{SOURCE0}' | sha256sum -c -
%autosetup -n wind-source

%build
%make_build CFLAGS="%{optflags} -Isrc -MMD -MP" LDFLAGS="%{?build_ldflags}"

%install
%make_install PREFIX=%{_prefix}
%if 0%{?suse_version}
install -d '%{buildroot}%{_docdir}'
mv '%{buildroot}%{_datadir}/doc/wind' '%{buildroot}%{_docdir}/wind'
%endif

%check
test "$(./wind --version)" = 'Wind %{version}'

%files
%{_bindir}/wind
%{_datadir}/wind/
%{_docdir}/wind/
%dir %{_datadir}/licenses/wind
%license %{_datadir}/licenses/wind/*

%changelog
* Thu Dec 03 2026 Wind project <dz-red@users.noreply.github.com> - 2.0.0-1
- Package the stable upstream release.
