project(
  'plainroot-notifications', 'c', 'cpp',
  version: '0.4.0',
  license: 'GPL-3.0-or-later',
  license_files: ['LICENSE'],
  meson_version: '>= 1.3.0',
  default_options: ['warning_level=3', 'c_std=c11', 'cpp_std=c++23'],
)

systemd_dep = dependency('libsystemd')
glib_dep = dependency('glib-2.0', version: '>= 2.66')
toolkit_dep = dependency('plainroot-toolkit', version: '>= 0.22.11')
ui_dep = dependency('plainroot-ui')
i18n_dep = dependency('plainroot-i18n')
image_dep = dependency('plainroot-image')
headers = include_directories('include')

client = shared_library(
  'plainroot-notifications', ['src/bus_watch.c', 'src/client.c', 'src/history_client.c'],
  dependencies: [systemd_dep, glib_dep],
  include_directories: headers,
  gnu_symbol_visibility: 'hidden',
  version: meson.project_version(),
  soversion: '0',
  install: true,
)
install_headers('include/plainroot/notifications/client.h', subdir: 'plainroot/notifications')
import('pkgconfig').generate(client,
  name: 'plainroot-notifications',
  description: 'PlainrootDE freedesktop notification client',
  requires_private: [systemd_dep, glib_dep],
)

daemon = executable(
  'plainroot-notificationsd', ['src/bus_watch.c', 'src/daemon.cpp', 'src/icon.cpp', 'src/popup.cpp'],
  include_directories: headers,
  dependencies: [systemd_dep, glib_dep, toolkit_dep, ui_dep, i18n_dep, image_dep],
  cpp_args: ['-DPLAINROOT_NOTIFICATIONS_VERSION="@0@"'.format(meson.project_version())],
  install: true,
)
notifier = executable(
  'plainroot-notify', 'src/notify.c',
  dependencies: i18n_dep,
  include_directories: headers,
  link_with: client,
  install: true,
)

install_config = configuration_data()
install_config.set('DAEMON', get_option('prefix') / get_option('bindir') / 'plainroot-notificationsd')
configure_file(
  input: 'data/org.freedesktop.Notifications.service.in',
  output: 'org.freedesktop.Notifications.service',
  configuration: install_config,
  install_dir: get_option('datadir') / 'dbus-1/services',
)
configure_file(
  input: 'data/plainroot-notificationsd.service.in',
  output: 'plainroot-notificationsd.service',
  configuration: install_config,
  install_dir: get_option('datadir') / 'systemd/user',
)
subdir('po')

test('freedesktop notification protocol and notifier',
     find_program('dbus-run-session'),
     args: ['--', find_program('python3').full_path(), files('tests/protocol.py'), daemon, notifier],
     timeout: 20)
