
subdir('wfd')
subdir('cc')

gnome_nd_common_sources = [
  'nd-firewalld.c',
  'nd-sink.c',
  'nd-client-event.c',
  'nd-provider.c',
  'nd-meta-sink.c',
  'nd-meta-provider.c',
  'nd-wfd-mice-sink.c',
  'nd-cc-sink.c',
  'nd-wfd-p2p-sink.c',
  'nd-wfd-p2p-provider.c',
  'nd-nm-device-registry.c',
  'nd-dummy-provider.c',
  'nd-dummy-wfd-sink.c',
  'nd-dummy-cc-sink.c',
  'nd-pulseaudio.c',
  'nd-uri-helpers.c',
]

systemd_sources = [
  'nd-sd-wfd-mice-provider.c',
  'nd-sd-cc-provider.c',
]

avahi_sources = [
  'nd-wfd-mice-provider.c',
  'nd-cc-provider.c',
]

if get_option('systemd_resolved')
  gnome_nd_common_sources += systemd_sources
else
  gnome_nd_common_sources += avahi_sources
endif

enum_headers = files('nd-sink.h')

enum_sources = gnome.mkenums_simple(
  'nd-enum-types',
  sources: enum_headers,
)
gnome_nd_common_sources += enum_sources

gnome_nd_common_deps = [
  dependency('gio-2.0', version: '>= 2.50'),
  dependency('gstreamer-1.0', version: '>= 1.14'),
  dependency('gstreamer-pbutils-1.0', version: '>= 1.14'),
  dependency('gstreamer-video-1.0'),
  dependency('gstreamer-plugins-base-1.0'),
  dependency('gstreamer-rtsp-server-1.0'),
  dependency('gtk4', version: '>= 4.13.0'),
  dependency('libnm', version: '>= 1.15'),
  dependency('libportal-gtk4', version: '>= 0.7'),
  dependency('libpulse-mainloop-glib'),
  dependency('libadwaita-1', version: '>= 1.6.0'),
]

if get_option('systemd_resolved')
  gnome_nd_common_deps += [
    dependency('libsystemd', version: '>=259')
  ]
else
  gnome_nd_common_deps += [
    dependency('avahi-client'),
    dependency('avahi-gobject'),
  ]
endif

gnome_nd_common_deps += wfd_server_deps
gnome_nd_common_deps += cc_deps

client_event_test = executable('test-client-event',
  '../tests/test-client-event.c', 'nd-client-event.c',
  include_directories: include_directories('.'),
  dependencies: dependency('gio-2.0'),
  build_by_default: false,
)
test('client-event', client_event_test)

mice_client_event_test = executable('test-mice-client-event',
  '../tests/test-mice-client-event.c', 'nd-sink.c', 'nd-client-event.c',
  enum_sources,
  include_directories: include_directories('.'),
  dependencies: gnome_nd_common_deps,
  link_with: wfd_server,
  build_by_default: false,
)
test('mice-client-event', mice_client_event_test)

p2p_client_event_test = executable('test-p2p-client-event',
  '../tests/test-p2p-client-event.c', 'nd-sink.c', 'nd-client-event.c', 'nd-firewalld.c',
  enum_sources,
  include_directories: include_directories('.'),
  dependencies: gnome_nd_common_deps,
  link_with: wfd_server,
  build_by_default: false,
)
test('p2p-client-event', p2p_client_event_test)

test('p2p-profile', executable('test-p2p-profile',
  '../tests/test-p2p-profile.c', 'nd-sink.c', 'nd-client-event.c', 'nd-firewalld.c',
  enum_sources,
  include_directories: include_directories('.'),
  dependencies: gnome_nd_common_deps,
  link_with: wfd_server,
  build_by_default: false))

test('p2p-discovery', executable('test-p2p-discovery',
  '../tests/test-p2p-discovery.c', enum_sources[1],
  include_directories: include_directories('.'),
  dependencies: gnome_nd_common_deps,
  build_by_default: false))

# Daemon sources and dependencies
gnome_nd_daemon_sources = [
  'daemon/main.c',
  'daemon/nd-daemon.c',
  'nd-manager.c',
  'nd-systemd-helpers.c',
]

gnome_nd_daemon_sources += gnome_nd_common_sources

gnome_nd_daemon_sources += gnome.gdbus_codegen(
  'nd-dbus-manager',
  'org.gnome.NetworkDisplays.Manager.xml',
  interface_prefix: 'org.gnome.NetworkDisplays.',
  namespace: 'NdDBus'
)

gnome_nd_daemon_sources += gnome.gdbus_codegen(
  'nd-dbus-systemd',
  'org.freedesktop.systemd1.Manager.xml',
  interface_prefix: 'org.freedesktop.systemd1.Manager.',
  namespace: 'NdDBus'
)

gnome_nd_daemon_deps = []
gnome_nd_daemon_deps += gnome_nd_common_deps

# Stream sources and dependencies
gnome_nd_stream_sources = [
  'stream/main.c',
  'stream/nd-stream.c',
]

gnome_nd_stream_sources += gnome_nd_common_sources

gnome_nd_stream_deps = []
gnome_nd_stream_deps += gnome_nd_common_deps

# App sources and dependencies
gnome_nd_app_sources = [
  'app/nd-file-player.c',
  'app/nd-queue-dialog.c',
  'nd-media-queue.c',
  'nd-file-info.c',
  'nd-file-stream.c',
  'nd-relay-stream.c',
  'nd-cast-receiver.c',
  'nd-avahi-publisher.c',
  'nd-route.c',
  'nd-go-client.c',
  'nd-source-spec.c',
  'nd-cast-session.c',
  'nd-capture-source.c',
  'app/main.c',
  'app/nd-codec-install.c',
  'app/nd-local-player.c',
  'app/nd-qr-widget.c',
  'app/nd-receiver-page.c',
  'app/nd-sink-list-model.c',
  'app/nd-sink-row.c',
  'app/nd-window.c',
]

gnome_nd_app_sources += gnome.compile_resources(
  'gnome-nd-resources',
  'gnome-network-displays.gresource.xml',
  c_name: 'gnome_screencast'
)

gnome_nd_app_sources += gnome_nd_common_sources

gnome_nd_app_deps = []
gnome_nd_app_deps += gnome_nd_common_deps
file_bridge_dep = dependency('gstreamer-app-1.0', version: '>= 1.20')
gnome_nd_app_deps += file_bridge_dep

if build_daemon
  executable('gnome-network-displays-daemon',
    gnome_nd_daemon_sources,
    dependencies: gnome_nd_daemon_deps,
    install: true,
    link_with: [wfd_server, cc_cast_channel],
  )
  executable('gnome-network-displays-stream',
    gnome_nd_stream_sources,
    dependencies: gnome_nd_stream_deps,
    install: true,
    link_with: [wfd_server, cc_cast_channel],
    install_dir: join_paths(get_option('prefix'), 'libexec')
  )
endif

if build_app
  executable('gnome-network-displays',
    gnome_nd_app_sources,
    dependencies: gnome_nd_app_deps,
    install: true,
    link_with: [wfd_server, cc_cast_channel],
  )
endif


test('public-protocol', executable('test-public-protocol',
  '../tests/test-public-protocol.c', enum_sources[1],
  include_directories: include_directories('.'),
  dependencies: gnome_nd_common_deps,
  build_by_default: false))

test('wfd-pattern', executable('test-wfd-pattern',
  '../tests/test-wfd-pattern.c', gnome_nd_common_sources,
  include_directories: include_directories('.'),
  dependencies: gnome_nd_common_deps,
  link_with: [wfd_server, cc_cast_channel],
  build_by_default: false))

test('cast-session', executable('test-cast-session',
  '../tests/test-cast-session.c', 'nd-sink.c', 'nd-source-spec.c',
  'nd-cast-session.c', enum_sources,
  include_directories: include_directories('.'),
  dependencies: gnome_nd_common_deps,
  build_by_default: false))

test('pulse-offline', executable('test-pulse-offline',
  '../tests/test-pulse-offline.c', 'nd-pulseaudio.c',
  include_directories: include_directories('.'),
  dependencies: gnome_nd_common_deps,
  build_by_default: false), timeout: 8)

go_client_test = executable('test-go-client',
  '../tests/test-go-client.c', 'nd-go-client.c',
  include_directories: include_directories('.'),
  dependencies: [dependency('gio-2.0'), dependency('json-glib-1.0')],
  build_by_default: false)
test('go-client', go_client_test,
  args: [join_paths(meson.project_source_root(), 'tests', 'fake-go.py')],
  timeout: 45)

if go2tv_module != ''
  test('go-client-real', go_client_test,
    args: [join_paths(meson.project_build_root(), 'gnd-go2tv'), 'real'],
    depends: go_helper)
endif

test('route', executable('test-route',
  '../tests/test-route.c', 'app/nd-sink-list-model.c', 'nd-route.c', gnome_nd_common_sources,
  include_directories: include_directories('.'),
  dependencies: gnome_nd_common_deps,
  link_with: [wfd_server, cc_cast_channel],
  build_by_default: false))

test('file-info', executable('test-file-info',
  '../tests/test-file-info.c', 'nd-file-info.c',
  include_directories: include_directories('.'),
  dependencies: gnome_nd_common_deps,
  build_by_default: false), timeout: 90)

test('file-stream', executable('test-file-stream',
  '../tests/test-file-stream.c', 'nd-file-info.c', 'nd-file-stream.c',
  include_directories: include_directories('.'),
  dependencies: gnome_nd_common_deps + [file_bridge_dep],
  build_by_default: false), timeout: 150)

test('cc-network', executable('test-cc-network',
  '../tests/test-cc-network.c', 'cc/cc-network.c',
  include_directories: include_directories('.'),
  dependencies: dependency('gio-2.0'),
  build_by_default: false))

test('cc-http', executable('test-cc-http',
  '../tests/test-cc-http.c',
  include_directories: include_directories('.'),
  dependencies: cc_deps,
  link_with: cc_cast_channel,
  build_by_default: false),
  env: ['G_DEBUG=fatal-criticals', 'G_MESSAGES_DEBUG=all'], timeout: 45)

test('capture-source', executable('test-capture-source',
  '../tests/test-capture-source.c', 'nd-capture-source.c',
  include_directories: include_directories('.'),
  dependencies: [dependency('gio-2.0'), dependency('gstreamer-video-1.0')],
  build_by_default: false),
  env: ['G_DEBUG=fatal-criticals'])

test('desktop-timeout', executable('test-desktop-timeout',
  '../tests/test-desktop-timeout.c', 'app/nd-file-player.c',
  'nd-go-client.c', 'nd-route.c', 'nd-source-spec.c', gnome_nd_common_sources,
  c_args: ['-DND_TEST_CONNECT_MS=600',
           '-DND_TEST_HELPER="' + meson.project_source_root() + '/tests/fake-desktop-timeout.py"'],
  include_directories: include_directories('.'),
  dependencies: gnome_nd_common_deps,
  link_with: [wfd_server, cc_cast_channel],
  build_by_default: false),
  env: ['LC_ALL=C', 'G_DEBUG=fatal-criticals'], timeout: 25)

test('firewalld', executable('test-firewalld',
  '../tests/test-firewalld.c', 'nd-firewalld.c',
  include_directories: include_directories('.'),
  dependencies: dependency('gio-2.0'),
  build_by_default: false), timeout: 35)

test('media-queue', executable('test-media-queue',
  '../tests/test-media-queue.c', 'nd-media-queue.c',
  include_directories: include_directories('.'),
  dependencies: dependency('gio-2.0'),
  build_by_default: false),
  env: ['G_DEBUG=fatal-criticals'])

test('subtitle', executable('test-subtitle',
  '../tests/test-subtitle.c', 'nd-file-info.c', 'nd-file-stream.c',
  include_directories: include_directories('.'),
  dependencies: gnome_nd_common_deps + [file_bridge_dep],
  build_by_default: false), timeout: 120)

test('capture-crop', executable('test-capture-crop',
  '../tests/test-capture-crop.c', 'nd-capture-source.c',
  include_directories: include_directories('.'),
  dependencies: [dependency('gio-2.0'), dependency('gstreamer-video-1.0'), file_bridge_dep],
  build_by_default: false),
  env: ['G_DEBUG=fatal-criticals'])

test('qr-code', executable('test-qr-code',
  '../tests/test-qr-code.c', 'app/nd-qr-widget.c',
  include_directories: include_directories('.'),
  dependencies: [dependency('gtk4', version: '>= 4.13.0')],
  build_by_default: false),
  env: ['G_DEBUG=fatal-criticals'])

cast_receiver_test = executable('test-cast-receiver',
  '../tests/test-cast-receiver.c', 'nd-cast-receiver.c', 'nd-go-client.c',
  include_directories: include_directories('.'),
  dependencies: [dependency('gio-2.0'), dependency('json-glib-1.0'), dependency('gtk4', version: '>= 4.13.0')],
  build_by_default: false)
test('cast-receiver', cast_receiver_test,
  args: [join_paths(meson.project_source_root(), 'tests', 'fake-receiver.py')],
  env: ['G_DEBUG=fatal-criticals'], timeout: 20)
