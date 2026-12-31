project('gnome-network-displays', 'c',
  version: '0.99.0',
  meson_version: '>= 0.59.0',
)

gnome = import('gnome')
i18n = import('i18n')

datadir = get_option('datadir')
icondir = join_paths(datadir, 'icons')

config_h = configuration_data()
config_h.set_quoted('PACKAGE_VERSION', meson.project_version())
if get_option('gnomecast_preview')
  config_h.set('ND_GNOMECAST_PREVIEW', 1)
  config_h.set_quoted('ND_APPLICATION_ID', 'org.gnomecast.Preview')
  config_h.set_quoted('ND_APPLICATION_NAME', 'Gnomecast')
  config_h.set_quoted('GETTEXT_PACKAGE', 'gnomecast')
else
  config_h.set_quoted('ND_APPLICATION_ID', 'org.gnome.NetworkDisplays')
  config_h.set_quoted('ND_APPLICATION_NAME', 'GNOME Network Displays')
  config_h.set_quoted('GETTEXT_PACKAGE', 'gnome-network-displays')
endif
config_h.set_quoted('LOCALEDIR', join_paths(get_option('prefix'), get_option('localedir')))

helper_dir = join_paths(get_option('prefix'), get_option('libexecdir'))
config_h.set_quoted('ND_GO_HELPER_PATH', join_paths(helper_dir, 'gnd-go2tv'))
go2tv_module = get_option('go2tv_module')
if go2tv_module != ''
  if not go2tv_module.startswith('/')
    error('go2tv_module must be an absolute path')
  endif
  go_helper = custom_target('gnd-go2tv',
    output: 'gnd-go2tv',
    command: [find_program('python3'), files('scripts/build-go2tv.py'),
              find_program('go'), go2tv_module, '@OUTPUT@'],
    build_always_stale: true,
    build_by_default: true,
    install: true,
    install_dir: helper_dir,
  )
endif

if get_option('systemd_resolved')
  config_h.set('HAVE_SYSTEMD_RESOLVED', 1)
else
  config_h.set('HAVE_AVAHI', 1)
endif

configure_file(
  output: 'gnome-network-displays-config.h',
  configuration: config_h,
)
add_project_arguments([
  '-I' + meson.current_build_dir(),
  '-DG_LOG_DOMAIN="Gnd"',
], language: 'c')

enable_firewalld_zone = get_option('firewalld_zone')
build_daemon = get_option('build_daemon')
build_app = get_option('build_app')

subdir('data')
subdir('src')
if build_app
  subdir('po')
endif

gnome.post_install(
  gtk_update_icon_cache: true,
  update_desktop_database: true,
)
