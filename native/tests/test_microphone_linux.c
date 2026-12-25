/* c/microphone_linux.c against a PulseAudio server of its own, with microphones that are made up and hear a tone. No real device is
 * opened, and a server that already runs is left alone. Skipped where pulseaudio or pactl is missing. */
#include "../c/uv_internal.h"
#include "check.h"
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>

static char dir[700], path[800];
#define RUN(call) do { tests++; call; } while (0)

static int ask(const char *format, const char *with) {      /* pactl; the number it prints, or -1 */
    char command[400], line[64] = "";
    snprintf(command, sizeof command, format, with);
    FILE *p = popen(command, "r");
    char *got = fgets(line, sizeof line, p);
    return pclose(p) ? -1 : got ? atoi(line) : 0;
}
static bool news(uint64_t *seen) {
    for (int i = 0; i < 300; i++, usleep(10000))
        if (uv_devices_generation() != *seen) return *seen = uv_devices_generation(), true;
    return false;
}
static void devices(const char *preferred, bool second) {
    uv_device d[8];
    uv_error err = {0};
    int32_t n = uv_devices(d, 8, &err), found = 0;
    CHECK(n == (second ? 2 : 1), "%d %s", n, err.text);     /* the monitors of the loudspeakers do not count */
    for (int32_t i = 0; i < n; i++) {
        found += !strcmp(d[i].id, "cpal:Test Mic") && !strcmp(d[i].name, "Test Mic");
        CHECK(d[i].is_default == !strcmp(d[i].name, preferred), "%s", d[i].name);
    }
    CHECK(found == 1);
}
/* The recorded tone: how often it crosses zero, and how loud it is. */
static void tone(uint64_t ms, double hertz) {
    static float x[16000 * 10];
    uint8_t head[68];
    FILE *f = fopen(path, "rb");
    size_t n = f && fread(head, 68, 1, f) == 1 ? fread(x, 4, sizeof x / 4, f) : 0, up = 0;
    float peak = 0;
    if (f) fclose(f);
    CHECK(n >= 16 * ms - 16 && n <= 16 * ms + 16 && n > 8000, "%zu samples, %llu ms", n, (unsigned long long)ms);
    if (n <= 8000) return;
    size_t from = n / 4, to = n * 3 / 4;                    /* its middle */
    for (size_t i = from; i < to; i++) up += x[i - 1] < 0 && x[i] >= 0, peak = fabsf(x[i]) > peak ? fabsf(x[i]) : peak;
    double heard = (double)up * 16000 / (double)(to - from);
    CHECK(peak > .01f && fabs(heard - hertz) < 12, "%.0f Hz, peak %f", heard, (double)peak);
}
/* A made-up loudspeaker plays up to 2 s ahead before the microphone behind it gives its first sample. */
static void hear(uv_recorder *r) {
    for (int i = 0; i < 1000 && uv_recorder_level(r) == 0; i++) usleep(10000);
    CHECK(uv_recorder_is_recording(r) && uv_recorder_level(r) > 0);
    usleep(1200000);
}
static void records(const char *device, double hertz) {
    uv_recorder *r = uv_recorder_new();
    uv_error err = {0};
    uv_recording rec = {0};
    CHECK(uv_recorder_start(r, path, device, 16000, 1, NULL, &err), "%s", err.text);
    hear(r);
    CHECK(uv_recorder_stop(r, &rec, &err), "%s", err.text);
    CHECK(rec.duration_ms > 600 && rec.duration_ms < 9000, "%llu", (unsigned long long)rec.duration_ms);
    tone(rec.duration_ms, hertz);
    uv_recorder_free(r);
}
static void lost(int module) {
    uv_recorder *r = uv_recorder_new();
    uv_error err = {0};
    uv_recording rec = {0};
    char number[16];
    CHECK(uv_recorder_start(r, path, "cpal:Other Mic", 16000, 1, NULL, &err), "%s", err.text);
    hear(r);
    snprintf(number, sizeof number, "%d", module);
    CHECK(ask("pactl unload-module %s", number) >= 0);
    for (int i = 0; i < 300 && uv_recorder_is_recording(r); i++) usleep(10000);
    CHECK(!uv_recorder_is_recording(r));
    CHECK(uv_recorder_stop(r, &rec, &err) && rec.duration_ms > 500, "%s", err.text);        /* what was heard until then */
    tone(rec.duration_ms, 880);
    CHECK(!uv_recorder_start(r, path, "cpal:Other Mic", 16000, 1, NULL, &err)); SAYS(err, "input device not found: Other Mic");
    uv_recorder_free(r);
}

int main(void) {
    if (system("command -v pulseaudio >/dev/null && command -v pactl >/dev/null")) return puts("microphone: SKIPPED, no pulseaudio or pactl here"), 0;
    temp_dir(dir, sizeof dir, "pulse");
    snprintf(path, sizeof path, "%s/script", dir);
    FILE *f = fopen(path, "w");
    fprintf(f, "load-module module-native-protocol-unix auth-anonymous=1 socket=%s/native\n", dir);
    fputs("load-module module-null-sink sink_name=a rate=48000\nload-module module-sine sink=a frequency=440\n"
          "load-module module-remap-source source_name=mic master=a.monitor source_properties=\"device.description='Test Mic'\"\n"
          "load-module module-null-sink sink_name=b rate=44100\nload-module module-sine sink=b frequency=880\nset-default-source mic\n", f);
    fclose(f);
    char server[800], script[800];
    snprintf(server, sizeof server, "unix:%s/native", dir), strcpy(script, path);
    setenv("PULSE_SERVER", server, 1), setenv("PULSE_RUNTIME_PATH", dir, 1), setenv("PULSE_STATE_PATH", dir, 1);
    pid_t pid = fork();
    if (!pid) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        freopen("/dev/null", "w", stderr);
        execlp("pulseaudio", "pulseaudio", "--daemonize=no", "--use-pid-file=no", "--exit-idle-time=-1", "-n", "-F", script, (char *)NULL);
        _exit(127);
    }
    bool up = false;
    for (int i = 0; i < 300 && !(up = !system("pactl info >/dev/null 2>&1")); i++) usleep(50000);
    CHECK(up, "the PulseAudio of this test does not start");
    snprintf(path, sizeof path, "%s/r.wav", dir);
    if (up) {
        uint64_t seen = uv_devices_generation();
        devices("Test Mic", false);
        int module = ask("pactl load-module module-remap-source source_name=other master=b.monitor \"source_properties=\\\"device.description='Other Mic'\\\"\"%s", "");
        CHECK(module > 0 && news(&seen));
        RUN(devices("Test Mic", true));
        RUN(records(NULL, 440)); RUN(records("cpal:Test Mic", 440)); RUN(records("Other Mic", 880));
        RUN(records("cpal:pulse", 440));                  /* as UltraVox 0.13 saved it */
        CHECK(!ask("pactl set-default-source %s", "other") && news(&seen));
        RUN(devices("Other Mic", true));
        RUN(records("", 880));
        CHECK(!ask("pactl set-default-source %s", "mic") && news(&seen));
        RUN(lost(module));
        CHECK(news(&seen));
        kill(pid, SIGTERM), waitpid(pid, NULL, 0), pid = 0;
        CHECK(news(&seen));                                 /* the server is gone, and nothing hangs */
        uv_device d[4];
        uv_error err = {0};
        tests++;
        CHECK(uv_devices(d, 4, &err) >= 0 || strstr(err.text, "PulseAudio"), "%s", err.text);
    }
    if (pid) kill(pid, SIGKILL), waitpid(pid, NULL, 0);
    char clean[800];
    snprintf(clean, sizeof clean, "rm -rf '%s'", dir);
    CHECK(!system(clean));
    return report("microphone");
}
