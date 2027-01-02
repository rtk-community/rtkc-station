/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Ports, console et pilotes fictifs. L’horloge avance par les rappels du
 * moteur lui-même, sans attendre une minute pour chaque essai. */
#define _XOPEN_SOURCE 700
#include <dirent.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>

/* Pour le seul essai du balayage autorisé, rendre tous les descripteurs
 * vérifiables, même si le banc tourne sans accès au /proc de l'hôte. */
static int libre;
static DIR *proc_banc(const char *path)
{
    if (libre && !strcmp(path, "/proc")) return opendir("proc-libre");
    if (libre && !strcmp(path, "/proc/1/fd")) return opendir("proc-libre/1");
    return opendir(path);
}
#define opendir proc_banc
#include "../../station-chaines/src/st_hotplug.c"
#undef opendir
#include <assert.h>
#include <poll.h>

#define ID "dev/serial/by-id/"
#define PATH "dev/serial/by-path/"
#define TTY "sys/class/tty/"
#define ACTIVE TTY "console/active"
#define DRIVER TTY "ttyAMA0/device/driver"
#define A ID "usb-FTDI_A-if00-port0"
#define B ID "usb-FTDI_A-if01-port1"
#define MOSAIC ID "usb-Septentrio_Mosaic_44-if00"
#define MOSAIC2 ID "usb-Septentrio_Mosaic_44-if02"
#define CONFIG "cfg/station.toml"
#define FRESH "version = 1\n[station]\nauto_receivers = true\n[api]\nlisten = \"127.0.0.1:22780\"\n"

static const char gga[] = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n";
static unsigned restarts;

static void put(const char *file, const char *text)
{
    FILE *f = fopen(file, "w");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}

static int port(void)
{
    int m = posix_openpt(O_RDWR | O_NONBLOCK | O_NOCTTY);
    assert(m >= 0 && !grantpt(m) && !unlockpt(m));
    int fd = open(ptsname(m), O_RDWR | O_NOCTTY);
    struct termios t;
    assert(fd >= 0 && !tcgetattr(fd, &t) && !cfsetispeed(&t, B115200) && !cfsetospeed(&t, B115200));
    assert(!tcsetattr(fd, TCSANOW, &t));
    close(fd);
    return m;
}

static void inventory(const char *expected)
{
    st_serial_entry *e;
    size_t n;
    assert(st_serial_collect(true, &e, &n));
    assert(n == (size_t)(expected != nullptr));
    if (expected) assert(!strcmp(e[0].path, expected) && st_serial_current(&e[0]));
    sj *settings = st_serial_candidates();
    assert(settings && sj_len(settings) == n);
    if (expected) {
        const char *name;
        size_t len;
        assert(sj_as_str(sj_get(sj_at(settings, 0), "path"), &name, &len) && !strcmp(name, expected));
    }
    sj_free(settings);
    st_serial_entries_free(e, n);
}

static void filters(int m)
{
    assert(!symlink(ptsname(m), "dev/ttyAMA0"));
    assert(!symlink("../../ttyAMA0", ID "console-alias"));
    inventory(nullptr);
    put(ACTIVE, "tty0 ttyAMA0\n");
    inventory(nullptr);
    put(ACTIVE, "tty0 ttyAMA01\n");
    const char *modem[] = {"option", "option1", "qcserial", "sierra"};
    for (size_t i = 0; i < sizeof modem / sizeof *modem; ++i) {
        assert(!symlink(modem[i], DRIVER));
        inventory(nullptr);
        assert(!unlink(DRIVER));
    }
    assert(!symlink("../../ttyAMA0", PATH "soc-serial"));
    inventory(ID "console-alias");
    assert(!unlink(ID "console-alias"));
    inventory(PATH "soc-serial");
    assert(!unlink(PATH "soc-serial"));
    inventory("dev/ttyAMA0");
    assert(!unlink("dev/ttyAMA0"));
    assert(!symlink(ptsname(m), "dev/rfcomm0") && !symlink("../../rfcomm0", ID "radio"));
    inventory(nullptr);
    assert(!unlink(ID "radio") && !unlink("dev/rfcomm0"));
    assert(!symlink(ptsname(m), "dev/ttyS0"));
    put(TTY "ttyS0/type", "0\n");
    inventory(nullptr);
    put(TTY "ttyS0/type", "4\n");
    inventory("dev/ttyS0");
    put(ACTIVE, "\n");
    inventory(nullptr);
    assert(!unlink(ACTIVE));
    inventory(nullptr);
    assert(!unlink("dev/ttyS0"));
}

static void restart(void *arg) { ++*(unsigned *)arg; }

static void tick(st_hotplug *h)
{
    assert(evtimer_pending(h->timer, nullptr) && !event_del(h->timer));
    timer_cb(-1, EV_TIMEOUT, h);
}

static st_hotplug *start(struct event_base *base, bool fresh)
{
    if (fresh) put(CONFIG, FRESH);
    restarts = 0;
    st_hotplug *h = st_hotplug_start(base, CONFIG, ST_MODE_PRO, restart, &restarts);
    assert(h);
    tick(h);
    assert(h->has_cfg && h->initial == fresh && h->step == 1);
    return h;
}

static void listen_port(st_hotplug *h)
{
    assert(h->step == 1);
    tick(h);
    assert(h->step == 2 && h->fd >= 0 && (fcntl(h->fd, F_GETFL) & O_ACCMODE) == O_RDONLY);
    struct termios t;
    assert(!tcgetattr(h->fd, &t) && !(t.c_cflag & HUPCL));
}

static void silent(int m)
{
    uint8_t c;
    assert(read(m, &c, 1) == -1 && (errno == EAGAIN || errno == EIO));
}

static void send_frame(st_hotplug *h, int m, const void *buf, size_t n)
{
    const size_t total = h->blen + n;
    assert(write(m, buf, n) == (ssize_t)n);
    while (h->blen < total) {
        struct pollfd p = {.fd = h->fd, .events = POLLIN};
        assert(poll(&p, 1, 1000) == 1 && (p.revents & POLLIN));
        on_read(h->fd, EV_READ, h);
    }
    silent(m);
}

static void rtcm(st_hotplug *h, int m, unsigned type)
{
    uint8_t f[] = {0xd3, 0, 3, (uint8_t)(type >> 4), (uint8_t)(type << 4), 0, 0, 0, 0};
    uint32_t crc = gc_crc24q(f, 6);
    f[6] = (uint8_t)(crc >> 16);
    f[7] = (uint8_t)(crc >> 8);
    f[8] = (uint8_t)crc;
    send_frame(h, m, f, sizeof f);
}

static void check_added(st_hotplug *h, const char *path, const char *format, uint32_t baud)
{
    detected *d = det_find(h, path);
    assert(d && d->observations && !strcmp(d->state, "added") && !strcmp(d->format, format));
    assert(h->step == 4 && st_write_permit_taken() && !restarts);
    tick(h);
    assert(restarts == 1 && !evtimer_pending(h->timer, nullptr));
    st_config cfg;
    ge_ds err = {0};
    assert(!st_config_load(CONFIG, &cfg, &err));
    assert(cfg.n_pipelines == 1 && !cfg.n_hub && cfg.auto_receivers);
    const st_pipeline *p = cfg.pipelines;
    assert(!strcmp(p->id, "base") && p->enabled && !p->has_station && p->n_inputs == 1 && p->n_outputs == 1);
    assert(p->inputs->kind == ST_IN_SERIAL && !strcmp(p->inputs->device, path) && p->inputs->baud == baud);
    const st_output *o = p->outputs;
    assert(o->kind == ST_OUT_RINEX && !strcmp(o->rinex_version, "3.04") && o->period == ST_RINEX_DAILY &&
           o->interval_s == 30 && o->gzip && !o->hatanaka && o->keep_days == 30);
    st_config_free(&cfg);
    ge_ds_free(&err);
    st_hotplug_free(h);
    st_write_permit_release(); /* la relance réelle quitte le processus */
}

static void two_ports(struct event_base *base, int a, int b)
{
    assert(!symlink(ptsname(a), A) && !symlink(ptsname(b), B));
    st_hotplug *h = start(base, true);
    listen_port(h);
    rtcm(h, a, 1077);
    tick(h);
    assert(!st_write_permit_taken() && h->step == 1);
    listen_port(h);
    rtcm(h, b, 1087);
    tick(h);
    assert(h->step == 3 && !restarts && h->n_det == 2);
    assert(!strcmp(h->det[0].reason, "several") && !strcmp(h->det[1].reason, "several"));
    assert(!unlink(B) && st_write_permit_acquire());
    tick(h);
    assert(h->step == 3 && st_write_permit_taken());
    char *text = st_read_small(CONFIG, 4096, nullptr);
    assert(text && !strcmp(text, FRESH));
    free(text);
    st_write_permit_release();
    tick(h);
    check_added(h, A, "rtcm", 115200);

    /* Même avec auto_receivers=true, une deuxième détection ne peut
     * écrire, ni rouvrir le port actif. Une chaîne suspendue le garde. */
    assert(!symlink(ptsname(b), ID "usb-Other-if01"));
    for (unsigned disabled = 0; disabled < 2; ++disabled) {
        if (disabled)
            put(CONFIG, FRESH "[[pipeline]]\nid=\"base\"\nenabled=false\n[[pipeline.input]]\n"
                              "kind=\"serial\"\ndevice=\"" A "\"\nbaud=115200\n");
        text = st_read_small(CONFIG, 4096, nullptr);
        h = start(base, false);
        assert(!strcmp(h->d.path, ID "usb-Other-if01"));
        listen_port(h);
        rtcm(h, b, 1077);
        tick(h);
        char *after = st_read_small(CONFIG, 4096, nullptr);
        assert(h->step == 3 && !restarts && after && text && !strcmp(text, after));
        free(after);
        free(text);
        assert(h->n_det == 1 && !strcmp(h->det->state, "to_configure"));
        sj *o = st_hotplug_detected(h, h->det->path);
        assert(o && !sj_get(o, "reason"));
        sj_free(o);
        st_hotplug_free(h);
    }
    assert(!unlink(A) && !unlink(ID "usb-Other-if01"));
}

static void mosaic(struct event_base *base, int a, int b)
{
    assert(!symlink(ptsname(a), MOSAIC) && !symlink(ptsname(b), MOSAIC2));
    st_hotplug *h = start(base, true);
    ge_bytes block = {0};
    uint8_t body[12] = {0};
    assert(ge_sbf_block(GE_SBF_MEAS_EPOCH, 0, body, sizeof body, &block) == GC_OK);
    for (int i = 0; i < 2; ++i) {
        assert(h->n_bauds == 1);
        listen_port(h);
        send_frame(h, i ? b : a, block.b, block.n);
        tick(h);
    }
    ge_bytes_free(&block);
    check_added(h, MOSAIC, "sbf", 115200);
    assert(!unlink(MOSAIC) && !unlink(MOSAIC2));
}

/* L'esclave est détenu sans verrou par un autre compte si le banc
 * dispose de deux UID. Sinon, le noyau interdit la même lecture de fd
 * avec PR_SET_DUMPABLE, sans privilège ni compte supplémentaire. */
static void lecteur_invisible(struct event_base *base, int a)
{
    assert(!symlink(ptsname(a), A));
    int lecteur = open(A, O_RDONLY | O_NOCTTY | O_NONBLOCK);
    struct termios t;
    assert(lecteur >= 0 && !tcgetattr(lecteur, &t));
    assert(!cfsetispeed(&t, B460800) && !cfsetospeed(&t, B460800) && !tcsetattr(lecteur, TCSANOW, &t));
    int attendu[2], fin[2];
    assert(!pipe(attendu) && !pipe(fin));
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
        close(attendu[0]);
        close(fin[1]);
        if (geteuid() == 0 && setuid(65534)) assert(errno == EINVAL || errno == EPERM);
        assert(!prctl(PR_SET_DUMPABLE, 0, 0, 0, 0));
        assert(write(attendu[1], "x", 1) == 1);
        char c;
        assert(read(fin[0], &c, 1) == 0);
        /* Sous valgrind, _exit compterait la mémoire héritée du parent comme perdue ici. */
        execl("/bin/true", "true", (char *)nullptr);
        _exit(1);
    }
    close(lecteur);
    close(attendu[1]);
    close(fin[0]);
    char c;
    assert(read(attendu[0], &c, 1) == 1);
    st_hotplug *h = start(base, true);
    tick(h);
    /* Un processus privilégié qui voit malgré tout le lecteur le signale occupé. */
    if (h->step == 2) {
        assert(!tcgetattr(h->fd, &t) && cfgetospeed(&t) == B460800);
        tick(h);
        assert(h->step == 3 && !strcmp(h->det->reason, "nothing"));
    } else assert(h->step == 3 && !strcmp(h->det->reason, "busy"));
    assert(!tcgetattr(a, &t) && cfgetospeed(&t) == B460800);
    silent(a);
    st_hotplug_free(h);
    close(fin[1]);
    close(attendu[0]);
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(!unlink(A));
}

static void retries(struct event_base *base, int a)
{
    assert(!symlink(ptsname(a), "dev/ttyACM0"));
    int other = open("dev/ttyACM0", O_RDWR | O_NOCTTY);
    struct termios before, after;
    assert(other >= 0 && !flock(other, LOCK_EX | LOCK_NB) && !tcgetattr(other, &before));
    assert(!cfsetospeed(&before, B9600) && !cfsetispeed(&before, B9600) && !tcsetattr(other, TCSANOW, &before));
    st_hotplug *h = start(base, true);
    tick(h);
    assert(h->step == 3 && !strcmp(h->det->reason, "busy"));
    assert(!tcgetattr(other, &after) && cfgetospeed(&after) == B9600);
    close(other);
    libre = 1;
    tick(h);
    assert(h->step == 3 && h->det->retry_at > st_mono_ms() + 55000);
    for (int pass = 0; pass < 2; ++pass) {
        h->det->retry_at = 0;
        tick(h);
        listen_port(h);
        assert(h->n_bauds == 7 && !strcmp(h->det->reason, pass ? "nothing" : "busy"));
        assert(!tcgetattr(h->fd, &after) && cfgetospeed(&after) == B9600);
        int fd = h->fd;
        for (size_t i = 0; i < 7; ++i) {
            assert(h->baud_i == i && h->fd == fd);
            tick(h);
        }
        assert(h->step == 3 && h->fd == -1 && !strcmp(h->det->reason, "nothing"));
    }

    /* Une mauvaise somme et une bonne ne suffisent pas. Deux bonnes
     * phrases laissent le temps de recevoir les mesures lentes. */
    h->det->retry_at = 0;
    tick(h);
    listen_port(h);
    char bad[sizeof gga];
    memcpy(bad, gga, sizeof gga);
    bad[1] = 'Z';
    send_frame(h, a, bad, sizeof bad - 1);
    send_frame(h, a, gga, sizeof gga - 1);
    tick(h);
    /* Une vraie phrase impose de rester au débit en place, même avec du bruit. */
    assert(h->step == 3 && !h->extended && !strcmp(h->det->reason, "nothing"));
    h->det->retry_at = 0;
    tick(h);
    listen_port(h);
    for (int i = 0; i < 2; ++i) send_frame(h, a, gga, sizeof gga - 1);
    tick(h);
    assert(h->extended && h->step == 2);
    h->started -= 36000;
    tick(h);
    assert(h->step == 3 && !strcmp(h->det->reason, "nmea_only") && !restarts);
    h->det->retry_at = 0;
    tick(h);
    listen_port(h);
    rtcm(h, a, 1005);
    tick(h);
    assert(h->extended);
    h->started -= 36000;
    tick(h);
    assert(h->step == 3 && !strcmp(h->det->reason, "no_observations"));

    h->det->retry_at = 0;
    tick(h);
    listen_port(h);
    tick(h);
    assert(h->baud_i == 1);
    while (h->bauds[h->baud_i] != 460800) {
        assert(h->baud_i + 1 < h->n_bauds);
        tick(h);
    }
    rtcm(h, a, 1005);
    tick(h);
    h->started -= 30000;
    tick(h);
    assert(h->extended && h->step == 2);
    rtcm(h, a, 1077);
    tick(h);
    check_added(h, "dev/ttyACM0", "rtcm", 460800);
    libre = 0;
    assert(!unlink("dev/ttyACM0"));
}

static void ublox(struct event_base *base, int a)
{
    assert(!symlink(ptsname(a), ID "usb-u-blox_01-if00"));
    st_hotplug *h = start(base, true);
    assert(h->n_bauds == 1);
    listen_port(h);
    tick(h);
    assert(h->step == 3 && !strcmp(h->det->reason, "nothing"));
    assert(h->det->has_baud && h->det->baud == 115200);
    silent(a);
    h->det->retry_at = 0;
    tick(h);
    listen_port(h);
    uint8_t body[16] = {0}, *f = nullptr;
    size_t n;
    assert(ge_ubx_frame(2, 0x15, body, sizeof body, &f, &n) == GC_OK);
    send_frame(h, a, f, n);
    free(f);
    tick(h);
    check_added(h, ID "usb-u-blox_01-if00", "ubx", 115200);
    assert(!unlink(ID "usb-u-blox_01-if00"));
}

/* Le terminal ne donne des observations qu'à 115200. Au débit initial, seuls
 * des octets illisibles arrivent. Les lecteurs sont tous vérifiables ici. */
static void bruit_initial(struct event_base *base)
{
    int m = port();
    assert(!symlink(ptsname(m), A));
    int conf = open(A, O_RDWR | O_NOCTTY | O_NONBLOCK);
    struct termios t;
    assert(conf >= 0 && !tcgetattr(conf, &t));
    assert(!cfsetispeed(&t, B9600) && !cfsetospeed(&t, B9600) && !tcsetattr(conf, TCSANOW, &t));
    close(conf);
    libre = 1;
    st_hotplug *h = start(base, true);
    listen_port(h);
    assert(!tcgetattr(h->fd, &t) && cfgetospeed(&t) == B9600);
    const unsigned char bruit[] = {0xfe, 0x81, 0x8c, 0x8a, 0x11, 0x7f, 0xfe, 0x81};
    send_frame(h, m, bruit, sizeof bruit);
    tick(h);
    assert(h->step == 2 && !tcgetattr(h->fd, &t) && cfgetospeed(&t) == B115200);
    rtcm(h, m, 1077);
    tick(h);
    check_added(h, A, "rtcm", 115200);
    silent(m);
    close(m);
    assert(!unlink(A));
    libre = 0;
}

/* Un récepteur bavard lu à la mauvaise vitesse : des octets illisibles arrivent sans arrêt, et il en
 * reste à lire quand la Station a entendu assez de cette vitesse. Elle passe quand même à la suivante. */
static void bruit_continu(struct event_base *base)
{
    int m = port();
    assert(!symlink(ptsname(m), A));
    int conf = open(A, O_RDWR | O_NOCTTY | O_NONBLOCK);
    struct termios t;
    assert(conf >= 0 && !tcgetattr(conf, &t));
    assert(!cfsetispeed(&t, B9600) && !cfsetospeed(&t, B9600) && !tcsetattr(conf, TCSANOW, &t));
    close(conf);
    libre = 1;
    st_hotplug *h = start(base, true);
    listen_port(h);
    unsigned char bruit[1000];
    memset(bruit, 0xfe, sizeof bruit);
    while (h->blen + sizeof bruit < h->threshold) send_frame(h, m, bruit, sizeof bruit);
    const size_t reste = h->threshold - h->blen;
    assert(write(m, bruit, reste) == (ssize_t)reste && write(m, bruit, 500) == 500);
    while (h->blen && h->blen < h->threshold) {
        struct pollfd p = {.fd = h->fd, .events = POLLIN};
        assert(poll(&p, 1, 1000) == 1);
        on_read(h->fd, EV_READ, h);
    }
    assert(h->step == 2 && h->baud_i == 1 && !tcgetattr(h->fd, &t) && cfgetospeed(&t) == B115200);
    rtcm(h, m, 1077);
    tick(h);
    check_added(h, A, "rtcm", 115200);
    close(m);
    assert(!unlink(A));
    libre = 0;
}

int main(void)
{
    const char *dirs[] = {"cfg", "dev", "dev/serial", ID, PATH, "sys", "sys/class", TTY, TTY "console",
                          TTY "ttyAMA0", TTY "ttyAMA0/device", TTY "ttyS0"};
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; ++i) assert(!mkdir(dirs[i], 0700));
    assert(!setenv("STATION_SYS_DIR", "sys", 1) && !setenv("STATION_DEV_DIR", "dev", 1) &&
           !setenv("STATION_SERIAL_BY_ID", ID, 1) && !setenv("STATION_SERIAL_BY_PATH", PATH, 1));
    struct event_base *base = event_base_new();
    assert(base);
    assert(st_hotplug_native_label("usb-ublox_X20P-if00"));
    assert(!st_hotplug_native_label("usb-FTDI_00-if00"));
    int a = port(), b = port();
    filters(a);
    two_ports(base, a, b);
    mosaic(base, a, b);
    lecteur_invisible(base, a);
    assert(!mkdir("proc-libre", 0700) && !mkdir("proc-libre/1", 0700));
    retries(base, a);
    bruit_initial(base);
    bruit_continu(base);
    ublox(base, a);
    silent(a);
    silent(b);
    close(a);
    close(b);
    event_base_free(base);
    puts("Détection sur pseudo-terminaux, exclusions, délais, choix et enregistrement vérifiés.");
    return 0;
}
