%global debug_package %{nil}
Name: gnomecast
Version: 0.1.0
Release: 0.36.preview41%{?dist}
Summary: Gnomecast local network display and media sender (preview)
License: GPL-3.0-or-later AND MIT AND BSD-3-Clause AND BSD-2-Clause AND MPL-2.0 AND Apache-2.0
Source0: gnomecast.tar
ExclusiveArch: x86_64
Requires: gstreamer1-plugins-base
Requires: gstreamer1-plugins-good
Requires: gstreamer1-plugins-bad-free
Requires: pipewire-gstreamer
Requires: /usr/bin/ffmpeg
Requires: /usr/bin/ffprobe
Recommends: gstreamer1-plugin-openh264
Recommends: gstreamer1-plugin-libav
Recommends: google-noto-sans-arabic-vf-fonts
Recommends: xdg-desktop-portal-gnome
Recommends: avahi
Recommends: yt-dlp

%description
GTK sender derived from GNOME Network Displays and Go2TV.
This test build installs alongside the upstream application. Hardware
interoperability has not yet been qualified.

%prep
%setup -q -n gnomecast

%build
meson setup build --prefix=%{_prefix} --libexecdir=libexec/gnomecast \
  --buildtype=release -Dgnomecast_preview=true -Dbuild_daemon=false -Dfirewalld_zone=false
meson compile -C build -j 3

%check
meson test -C build --num-processes 2 --print-errorlogs
meson test -C build --num-processes 1 --repeat 30 --print-errorlogs cc-http
desktop-file-validate packaging/org.gnomecast.Preview.desktop
python3 tests/test-dlna.py "$PWD/gnd-go2tv"
python3 tests/check-reuse.py "$PWD/gnd-go2tv"

%install
install -Dm755 build/src/gnome-network-displays %{buildroot}%{_bindir}/gnomecast
install -Dm755 gnd-go2tv %{buildroot}%{_libexecdir}/gnomecast/gnd-go2tv
install -Dm644 packaging/org.gnomecast.Preview.desktop %{buildroot}%{_datadir}/applications/org.gnomecast.Preview.desktop
for mode in scalable symbolic; do
  suffix=
  if [ "$mode" = symbolic ]; then suffix=-symbolic; fi
  dir=icons/hicolor/$mode/apps
  install -Dm644 data/$dir/org.gnome.NetworkDisplays$suffix.svg %{buildroot}%{_datadir}/$dir/org.gnomecast.Preview$suffix.svg
done
for mo in build/po/*/LC_MESSAGES/*.mo; do
  locale=$(basename "$(dirname "$(dirname "$mo")")")
  install -Dm644 "$mo" "%{buildroot}%{_datadir}/locale/$locale/LC_MESSAGES/gnomecast.mo"
done
install -Dm644 data/gnome-shell-extension/gnomecast-keepalive@gnomecast.local/metadata.json \
  %{buildroot}%{_datadir}/gnome-shell/extensions/gnomecast-keepalive@gnomecast.local/metadata.json
install -Dm644 data/gnome-shell-extension/gnomecast-keepalive@gnomecast.local/extension.js \
  %{buildroot}%{_datadir}/gnome-shell/extensions/gnomecast-keepalive@gnomecast.local/extension.js

%files
%license COPYING go-licenses
%doc REVISION README.md
%{_bindir}/gnomecast
%{_libexecdir}/gnomecast/
%{_datadir}/applications/org.gnomecast.Preview.desktop
%{_datadir}/icons/hicolor/*/apps/org.gnomecast.Preview*.svg
%{_datadir}/locale/*/LC_MESSAGES/gnomecast.mo
%{_datadir}/gnome-shell/extensions/gnomecast-keepalive@gnomecast.local/
