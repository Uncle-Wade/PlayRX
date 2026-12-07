// Linux: keep_awake() (keep_awake.h). While a signal is acquired the computer neither sleeps nor blanks its screen:
//  - logind (any systemd Linux: a desktop, headless, the service): a "sleep" and "idle" inhibitor, held by
//    systemd-inhibit for as long as a child shell runs. That shell ends when told to or when Play RX itself has gone
//    (a crash too), so the inhibitor never outlives the program.
//  - the desktop (built with the window, a session bus there): the session manager's inhibitor (GNOME, Cinnamon,
//    MATE: idle and suspend), else the screen saver's (KDE, Xfce, LXQt ...: idle). Desktops blank the screen and
//    suspend on idle through these, not through logind. Released when asked, or when Play RX's bus connection ends.
// Lid and power button: still what the system is set to do (as on Windows).
#include "keep_awake.h"

#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <string>
#include <thread>

#include "log.h"

#ifdef ARX_LINUX_WINDOW
#include <gio/gio.h>
#endif

extern char **environ;

namespace arx::power {
namespace {
constexpr const char *kWhy = "Play RX is showing live video";

// logind, through systemd-inhibit (in its own process group, so one signal ends it and its shell together). The
// app blocks SIGINT / SIGTERM in every thread (main.cpp waits for them): the child gets an empty mask back.
pid_t logind_hold() {
  const std::string wait = "while kill -0 " + std::to_string(getpid()) + " 2>/dev/null; do sleep 5; done";
  const char *argv[] = {"systemd-inhibit", "--what=sleep:idle", "--who=Play RX", "--why=Showing live video", "--mode=block",
                        "sh", "-c", wait.c_str(), nullptr};
  posix_spawnattr_t a;
  posix_spawnattr_init(&a);
  posix_spawnattr_setflags(&a, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
  posix_spawnattr_setpgroup(&a, 0);
  sigset_t none, dfl;
  sigemptyset(&none);
  posix_spawnattr_setsigmask(&a, &none);
  sigemptyset(&dfl);
  sigaddset(&dfl, SIGTERM);
  sigaddset(&dfl, SIGINT);
  sigaddset(&dfl, SIGPIPE);
  posix_spawnattr_setsigdefault(&a, &dfl);
  pid_t pid = 0;
  const int rc = posix_spawnp(&pid, argv[0], nullptr, &a, const_cast<char *const *>(argv), environ);
  posix_spawnattr_destroy(&a);
  if (rc != 0) return 0;
  // (an inhibitor refused, or no logind: systemd-inhibit ends at once; reaped here, told in the log)
  std::thread([pid] {
    int st = 0;
    if (waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) != 0)
      KP_LOGW("power: systemd-inhibit ended (exit %d): logind may let the computer sleep", WEXITSTATUS(st));
  }).detach();
  return pid;
}
void logind_release(pid_t pid) {
  if (pid > 0) kill(-pid, SIGTERM);  // (the reaper thread above collects it)
}

#ifdef ARX_LINUX_WINDOW
struct Desktop {
  GDBusConnection *bus = nullptr;
  bool tried_bus = false;
  int kind = 0;  // 0 none, 1 org.gnome.SessionManager, 2 org.freedesktop.ScreenSaver
  guint32 cookie = 0;
};
Desktop g_desk;

guint32 call_cookie(const char *name, const char *path, const char *iface, const char *method, GVariant *args) {
  GError *e = nullptr;
  GVariant *r = g_dbus_connection_call_sync(g_desk.bus, name, path, iface, method, args, G_VARIANT_TYPE("(u)"),
                                            G_DBUS_CALL_FLAGS_NO_AUTO_START, 3000, nullptr, &e);
  if (!r) {
    if (e) g_error_free(e);
    return 0;
  }
  guint32 c = 0;
  g_variant_get(r, "(u)", &c);
  g_variant_unref(r);
  return c ? c : 1;  // (a cookie of 0 is valid for some: kept as "held")
}

const char *desktop_hold() {
  if (!g_desk.tried_bus) {
    g_desk.tried_bus = true;
    GError *e = nullptr;
    g_desk.bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &e);
    if (e) g_error_free(e);
  }
  if (!g_desk.bus) return nullptr;
  // GNOME, Cinnamon, MATE: idle (screen blank, idle suspend) and suspend
  if ((g_desk.cookie = call_cookie("org.gnome.SessionManager", "/org/gnome/SessionManager", "org.gnome.SessionManager",
                                   "Inhibit", g_variant_new("(susu)", "play-rx", 0u, kWhy, 4u | 8u)))) {
    g_desk.kind = 1;
    return "the desktop session's inhibitor";
  }
  // KDE, Xfce, LXQt and others: the screen saver (idle)
  if ((g_desk.cookie = call_cookie("org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver",
                                   "org.freedesktop.ScreenSaver", "Inhibit", g_variant_new("(ss)", "Play RX", kWhy)))) {
    g_desk.kind = 2;
    return "the screen saver's inhibitor";
  }
  return nullptr;
}
void desktop_release() {
  if (!g_desk.bus || !g_desk.kind) return;
  const guint32 c = g_desk.cookie;
  GVariant *r = g_desk.kind == 1
                    ? g_dbus_connection_call_sync(g_desk.bus, "org.gnome.SessionManager", "/org/gnome/SessionManager",
                                                  "org.gnome.SessionManager", "Uninhibit", g_variant_new("(u)", c),
                                                  nullptr, G_DBUS_CALL_FLAGS_NO_AUTO_START, 3000, nullptr, nullptr)
                    : g_dbus_connection_call_sync(g_desk.bus, "org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver",
                                                  "org.freedesktop.ScreenSaver", "UnInhibit", g_variant_new("(u)", c),
                                                  nullptr, G_DBUS_CALL_FLAGS_NO_AUTO_START, 3000, nullptr, nullptr);
  if (r) g_variant_unref(r);
  g_desk.kind = 0;
  g_desk.cookie = 0;
}
#endif
}  // namespace

void keep_awake(bool on) {
  static bool now = false;
  static pid_t logind = 0;
  if (on == now) return;
  now = on;
  if (on) {
    logind = logind_hold();
    const char *desk = nullptr;
#ifdef ARX_LINUX_WINDOW
    desk = desktop_hold();
#endif
    KP_LOGI("power: kept awake through %s%s%s", logind ? "logind (systemd-inhibit)" : "",
            logind && desk ? " and " : "", desk ? desk : logind ? "" : "nothing (no systemd-inhibit, no desktop inhibitor)");
  } else {
    logind_release(logind);
    logind = 0;
#ifdef ARX_LINUX_WINDOW
    desktop_release();
#endif
  }
}
}  // namespace arx::power
