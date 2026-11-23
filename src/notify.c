#include <plainroot/i18n/i18n.h>
#include <plainroot/notifications/client.h>

#include <errno.h>
#include <getopt.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TR(text) plainroot_i18n_gettext_v1("plainroot-notifications", text)

static void usage(FILE *stream) {
  fputs(TR("Usage: plainroot-notify [OPTIONS] SUMMARY [BODY]"), stream);
  fputc('\n', stream);
  fputs(TR("       plainroot-notify --close ID"), stream);
  fputc('\n', stream);
  fputs(TR("Options: --app-name NAME, --icon ICON, --urgency low|normal|critical,\n"
           "         --desktop-entry ID, --expire-time MS, --replace-id ID, --print-id"), stream);
  fputc('\n', stream);
}

static bool parse_number(const char *text, int64_t minimum, int64_t maximum, int64_t *value) {
  if (text[0] == '\0' || text[strspn(text, "-0123456789")] != '\0') return false;
  char *end = NULL;
  errno = 0;
  const int64_t number = strtoimax(text, &end, 10);
  if (errno != 0 || *end != '\0' || number < minimum || number > maximum) return false;
  *value = number;
  return true;
}

int main(int argc, char **argv) {
  plainroot_i18n_options_v1 locale = {.struct_size = sizeof(locale)};
  plainroot_i18n_initialize_v1(&locale, NULL, 0);
  plainroot_i18n_bind_domain_v1("plainroot-notifications", NULL, NULL, 0);

  plainroot_notification_v2 options_v2 = {
    .struct_size = sizeof(options_v2),
    .base = {
      .struct_size = sizeof(options_v2.base),
      .expire_timeout_ms = -1, .urgency = PLAINROOT_NOTIFICATION_NORMAL,
    },
  };
  plainroot_notification_v1 *request = &options_v2.base;
  static const struct option options[] = {
      {"app-name", required_argument, NULL, 'a'},
      {"desktop-entry", required_argument, NULL, 'd'},
      {"icon", required_argument, NULL, 'i'},
      {"urgency", required_argument, NULL, 'u'},
      {"expire-time", required_argument, NULL, 't'},
      {"replace-id", required_argument, NULL, 'r'},
      {"print-id", no_argument, NULL, 'p'},
      {"close", required_argument, NULL, 'c'},
      {"help", no_argument, NULL, 'h'},
      {NULL, 0, NULL, 0},
  };
  uint32_t close_id = 0;
  bool print = false, send_options = false;
  opterr = 0;
  int option;
  while ((option = getopt_long(argc, argv, "+a:d:i:u:t:r:pc:h", options, NULL)) != -1) {
    int64_t value;
    if (option == 'h') {
      usage(stdout);
      return 0;
    }
    if (option != 'c') send_options = true;
    switch (option) {
      case 'a': request->application = optarg; break;
      case 'd': options_v2.desktop_entry = optarg; break;
      case 'i': request->icon = optarg; break;
      case 'u':
        if (strcmp(optarg, "low") == 0) request->urgency = PLAINROOT_NOTIFICATION_LOW;
        else if (strcmp(optarg, "normal") == 0) request->urgency = PLAINROOT_NOTIFICATION_NORMAL;
        else if (strcmp(optarg, "critical") == 0) request->urgency = PLAINROOT_NOTIFICATION_CRITICAL;
        else goto invalid;
        break;
      case 't':
        if (!parse_number(optarg, -1, INT32_MAX, &value)) goto invalid;
        request->expire_timeout_ms = (int32_t)value;
        break;
      case 'r':
        if (!parse_number(optarg, 1, UINT32_MAX, &value)) goto invalid;
        request->replaces_id = (uint32_t)value;
        break;
      case 'c':
        if (close_id != 0 || !parse_number(optarg, 1, UINT32_MAX, &value)) goto invalid;
        close_id = (uint32_t)value;
        break;
      case 'p': print = true; break;
      default: goto invalid;
    }
  }

  plainroot_notifications_result_v1 result;
  uint32_t id = 0;
  if (close_id != 0) {
    if (send_options || optind != argc) goto invalid;
    result = plainroot_notifications_close_v1(close_id);
  } else {
    if (argc - optind < 1 || argc - optind > 2) goto invalid;
    request->summary = argv[optind];
    if (argc - optind == 2) request->body = argv[optind + 1];
    result = plainroot_notifications_send_v2(&options_v2, &id);
  }
  switch (result) {
    case PLAINROOT_NOTIFICATIONS_OK:
      if (print) printf("%" PRIu32 "\n", id);
      return 0;
    case PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT: goto invalid;
    case PLAINROOT_NOTIFICATIONS_UNAVAILABLE:
      fprintf(stderr, "%s\n", TR("The notification service is unavailable."));
      return 3;
    default:
      fprintf(stderr, "%s\n", TR("The notification request failed."));
      return 4;
  }

invalid:
  usage(stderr);
  return 2;
}
