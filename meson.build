project(
  'plainroot-notifications', 'c', 'cpp',
  version: '0.9.0',
  license: 'GPL-3.0-or-later',
  license_files: ['LICENSE'],
  meson_version: '>= 1.3.0',
  default_options: ['warning_level=3', 'c_std=c11', 'cpp_std=c++23'],
)

systemd_dep = dependency('libsystemd')
sqlite_dep = dependency('sqlite3')
sound_dep = dependency('libcanberra', version: '>= 0.29')
glib_dep = dependency('glib-2.0', version: '>= 2.66')
gio_dep = dependency('gio-2.0', version: '>= 2.66')
gio_unix_dep = dependency('gio-unix-2.0', version: '>= 2.66')
toolkit_dep = dependency('plainroot-toolkit', version: '>= 0.22.15')
ui_dep = dependency('plainroot-ui', version: '>= 0.34.9')
i18n_dep = dependency('plainroot-i18n')
image_dep = dependency('plainroot-image')
core_dep = dependency('plainroot-core', version: '>= 0.6.0')
xml_dep = dependency('libxml-2.0', version: '>= 2.13.0')
bidi_dep = dependency('fribidi')
headers = include_directories('include')

client = shared_library(
  'plainroot-notifications', ['src/bus_watch.c', 'src/client.c', 'src/history_client.c', 'src/markup.cpp'],
  dependencies: [systemd_dep, glib_dep, xml_dep],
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
  requires_private: [systemd_dep, glib_dep, xml_dep],
)

notification_icons = import('gnome').compile_resources(
  'plainroot-notification-icons', 'artwork/notification-icons.gresource.xml',
  source_dir: 'artwork', c_name: 'plainroot_notification_icons')
install_data('artwork/CREDITS.md',
  install_dir: get_option('datadir') / 'doc' / 'plainroot-notifications' / 'artwork')

notification_ui = shared_library(
  'plainroot-notifications-ui', 'src/body_view.cpp', 'src/symbolic_icon.cpp', notification_icons,
  dependencies: [gio_dep, toolkit_dep, ui_dep, image_dep, core_dep, bidi_dep],
  link_with: client,
  include_directories: headers,
  gnu_symbol_visibility: 'hidden',
  version: meson.project_version(),
  soversion: '0',
  install: true,
)
install_headers('include/plainroot/notifications/ui.h', subdir: 'plainroot/notifications')
import('pkgconfig').generate(notification_ui,
  name: 'plainroot-notifications-ui',
  description: 'PlainrootDE notification body rendering for toolkit consumers',
  requires: [toolkit_dep, ui_dep],
  requires_private: [gio_dep, image_dep, core_dep, bidi_dep],
)

daemon = executable(
  'plainroot-notificationsd',
  ['src/bus_watch.c', 'src/daemon.cpp', 'src/daemon_control.cpp', 'src/icon.cpp', 'src/popup.cpp',
   'src/retention.cpp', 'src/sound.cpp'],
  include_directories: headers,
  dependencies: [systemd_dep, sqlite_dep, sound_dep, glib_dep, gio_unix_dep, toolkit_dep,
                 ui_dep, i18n_dep, image_dep],
  link_with: [client, notification_ui],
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

markup_test = executable('plainroot-notification-markup-test', 'tests/markup_test.cpp',
                         include_directories: headers, link_with: client,
  build_by_default: get_option('build_tests'))
test('notification markup and plain text fallback', markup_test)

executable('plainroot-notification-action-fixture', 'tests/action_fixture.c',
           dependencies: systemd_dep,
  build_by_default: get_option('build_tests'))
