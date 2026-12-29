/* Éphémérides radiodiffusées, partie RTCM : port de `from_rtcm`, `to_rtcm`, `to_rtcm_glonass`
 * et `near_week` (crates/gnss-engine/src/eph.rs).
 *
 * Les messages 1019, 1020, 1042, 1044, 1045 et 1046 sont codés et décodés comme le fait la
 * crate rtcm-rs 0.11 (macro `df!`) : à l'encodage, valeur / résolution (dans le type du champ,
 * f32 ou f64), arrondi ± 0,5, conversion `as` saturante vers le type entier du champ (i8, i16,
 * i32, u16, u32), puis écriture des `len` bits de poids faible (complément à deux, ou signe et
 * valeur absolue pour les types SM de GLONASS) ; au décodage, lecture des bits, extension du
 * signe, puis `entier as f32/f64 * résolution`. Le seul contrôle de plage de rtcm-rs est celui
 * des champs à biais (DF040, DF134) : en dessous du biais, le message n'est pas produit. */
#include "gnss_engine/ge_eph.h"

#include <math.h>
#include <string.h>

#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_rs.h"

static const double SC = 3.141592653589793; /* demi-cercle → radian */

/* ---- near_week ------------------------------------------------------------------------------ */
ge_epoch ge_eph_near_week(int64_t week, double sow, ge_epoch near)
{
    ge_epoch e = ge_epoch_from_gps(week, sow);
    double d = ge_epoch_diff(e, near);
    if (d > (double)GE_WEEK_S / 2.0) return ge_epoch_from_gps(gc_wrap_sub(week, 1), sow);
    if (d < -(double)GE_WEEK_S / 2.0) return ge_epoch_from_gps(gc_wrap_add(week, 1), sow);
    return e;
}

/* `near_week_bdt` : la même chose en temps BeiDou (semaine BDT, secondes). */
ge_epoch ge_eph_near_week_bdt(int64_t week, double sow, ge_epoch near)
{
    ge_epoch e = ge_epoch_from_bdt(week, sow);
    double d = ge_epoch_diff(e, near);
    if (d > (double)GE_WEEK_S / 2.0) return ge_epoch_from_bdt(gc_wrap_sub(week, 1), sow);
    if (d < -(double)GE_WEEK_S / 2.0) return ge_epoch_from_bdt(gc_wrap_add(week, 1), sow);
    return e;
}

/* ---- Écriture (Assembler::put après conversion `as`) ---------------------------------------- */
static int64_t sat_i(double x, unsigned wbits)
{
    int64_t hi = (int64_t)(((uint64_t)1 << (wbits - 1)) - 1), lo = -hi - 1;
    int64_t v = gc_f64_as_i64(x);
    return v < lo ? lo : v > hi ? hi : v;
}

static uint64_t sat_u(double x, unsigned wbits)
{
    uint64_t hi = wbits >= 64 ? UINT64_MAX : ((uint64_t)1 << wbits) - 1;
    uint64_t v = gc_f64_as_u64(x);
    return v > hi ? hi : v;
}

static double rnd64(double v)
{
    return v + (v >= 0.0 ? 0.5 : -0.5);
}

static float rnd32(float v)
{
    return v + (v >= 0.0f ? 0.5f : -0.5f);
}

/* Signe et valeur absolue (`sign_fix_rev` des types SM), sur la largeur du type entier. */
static uint64_t sm_rev(int64_t v, unsigned wbits, unsigned len)
{
    uint64_t mask = wbits >= 64 ? UINT64_MAX : ((uint64_t)1 << wbits) - 1;
    uint64_t u = (uint64_t)v & mask, sb = (uint64_t)1 << (len - 1);
    if (u & sb) u = ((~u + 1) & mask) | sb;
    return u;
}

/* f64, entier signé de wbits bits (complément à deux), champ de len bits. */
static void p64s(gc_bitwriter *w, double x, double res, unsigned wbits, unsigned len)
{
    gc_bw_u(w, (uint64_t)sat_i(rnd64(x / res), wbits), len);
}
static void p64u(gc_bitwriter *w, double x, double res, unsigned wbits, unsigned len)
{
    gc_bw_u(w, sat_u(rnd64(x / res), wbits), len);
}
static void p64sm(gc_bitwriter *w, double x, double res, unsigned wbits, unsigned len)
{
    gc_bw_u(w, sm_rev(sat_i(rnd64(x / res), wbits), wbits, len), len);
}
static void p32s(gc_bitwriter *w, float x, float res, unsigned wbits, unsigned len)
{
    gc_bw_u(w, (uint64_t)sat_i((double)rnd32(x / res), wbits), len);
}
static void p32u(gc_bitwriter *w, float x, float res, unsigned wbits, unsigned len)
{
    gc_bw_u(w, sat_u((double)rnd32(x / res), wbits), len);
}
static void p32sm(gc_bitwriter *w, float x, float res, unsigned wbits, unsigned len)
{
    gc_bw_u(w, sm_rev(sat_i((double)rnd32(x / res), wbits), wbits, len), len);
}

/* ---- Lecture (Parser::parse puis `as f32/f64 * résolution`) --------------------------------- */
typedef struct {
    gc_bitreader br;
    bool bad;
} rd_t;

static uint64_t gu(rd_t *r, unsigned len)
{
    uint64_t v = 0;
    if (r->bad || !gc_br_u(&r->br, len, &v)) {
        r->bad = true;
        return 0;
    }
    return v;
}

static int64_t gs(rd_t *r, unsigned len)
{
    int64_t v = 0;
    if (r->bad || !gc_br_i(&r->br, len, &v)) {
        r->bad = true;
        return 0;
    }
    return v;
}

static int64_t gsm(rd_t *r, unsigned len)
{
    uint64_t u = gu(r, len), sb = (uint64_t)1 << (len - 1);
    return (u & sb) ? -(int64_t)(u & (sb - 1)) : (int64_t)u;
}

static double g64s(rd_t *r, unsigned len, double res)
{
    return (double)gs(r, len) * res;
}
static double g64u(rd_t *r, unsigned len, double res)
{
    return (double)gu(r, len) * res;
}
static double g64sm(rd_t *r, unsigned len, double res)
{
    return (double)gsm(r, len) * res;
}
static float g32s(rd_t *r, unsigned len, float res)
{
    return (float)gs(r, len) * res;
}
static float g32u(rd_t *r, unsigned len, float res)
{
    return (float)gu(r, len) * res;
}
static float g32sm(rd_t *r, unsigned len, float res)
{
    return (float)gsm(r, len) * res;
}

/* ---- from_rtcm ------------------------------------------------------------------------------ */
/* Champs communs aux messages GPS/QZSS (1019, 1044), dans l'ordre propre à chacun. */
typedef struct {
    uint64_t id, week, ura, iode, iodc, health;
    double idot, af0, m0, e, sqrt_a, omega0, i0, omega, omegadot;
    float toc, af2, af1, crs, dn, cuc, cus, toe, cic, cis, crc, tgd;
} lnav_t;

static void lnav_to_eph(const lnav_t *m, gc_constellation sys, ge_eph_source src, int64_t week, ge_epoch now,
                        ge_kepler_eph *k)
{
    memset(k, 0, sizeof *k);
    k->sat = gc_sat_new(sys, (uint8_t)m->id);
    k->source = src;
    k->iode = (uint32_t)m->iode;
    k->iodc = (uint32_t)m->iodc;
    k->toe = ge_eph_near_week(week, (double)m->toe, now);
    k->toc = ge_eph_near_week(week, (double)m->toc, now);
    k->sqrt_a = m->sqrt_a;
    k->e = m->e;
    k->i0 = m->i0 * SC;
    k->omega0 = m->omega0 * SC;
    k->omega = m->omega * SC;
    k->m0 = m->m0 * SC;
    k->delta_n = (double)m->dn * SC;
    k->omega_dot = m->omegadot * SC;
    k->idot = m->idot * SC;
    k->cuc = (double)m->cuc;
    k->cus = (double)m->cus;
    k->crc = (double)m->crc;
    k->crs = (double)m->crs;
    k->cic = (double)m->cic;
    k->cis = (double)m->cis;
    k->af0 = m->af0;
    k->af1 = (double)m->af1;
    k->af2 = (double)m->af2;
    k->tgd[0] = (double)m->tgd;
    k->tgd[1] = 0.0;
    k->ura_index = (uint8_t)m->ura;
    k->health = (uint32_t)m->health;
    k->healthy = m->health == 0;
}

static bool dec_1019(rd_t *r, ge_epoch now, ge_kepler_eph *k)
{
    lnav_t m;
    m.id = gu(r, 6);
    m.week = gu(r, 10);
    m.ura = gu(r, 4);
    (void)gu(r, 2);
    m.idot = g64s(r, 14, 0x1p-43);
    m.iode = gu(r, 8);
    m.toc = g32u(r, 16, 16.0f);
    m.af2 = g32s(r, 8, 0x1p-55f);
    m.af1 = g32s(r, 16, 0x1p-43f);
    m.af0 = g64s(r, 22, 0x1p-31);
    m.iodc = gu(r, 10);
    m.crs = g32s(r, 16, 0x1p-5f);
    m.dn = g32s(r, 16, 0x1p-43f);
    m.m0 = g64s(r, 32, 0x1p-31);
    m.cuc = g32s(r, 16, 0x1p-29f);
    m.e = g64u(r, 32, 0x1p-33);
    m.cus = g32s(r, 16, 0x1p-29f);
    m.sqrt_a = g64u(r, 32, 0x1p-19);
    m.toe = g32u(r, 16, 16.0f);
    m.cic = g32s(r, 16, 0x1p-29f);
    m.omega0 = g64s(r, 32, 0x1p-31);
    m.cis = g32s(r, 16, 0x1p-29f);
    m.i0 = g64s(r, 32, 0x1p-31);
    m.crc = g32s(r, 16, 0x1p-5f);
    m.omega = g64s(r, 32, 0x1p-31);
    m.omegadot = g64s(r, 24, 0x1p-43);
    m.tgd = g32s(r, 8, 0x1p-31f);
    m.health = gu(r, 6);
    (void)gu(r, 1);
    (void)gu(r, 1);
    if (r->bad) return false;
    int64_t week = ge_eph_resolve_week((int64_t)m.week, 10, now);
    lnav_to_eph(&m, GC_GPS, GE_SRC_GPS_LNAV, week, now, k);
    return true;
}

static bool dec_1044(rd_t *r, ge_epoch now, ge_kepler_eph *k)
{
    lnav_t m;
    m.id = gu(r, 4);
    m.toc = g32u(r, 16, 16.0f);
    m.af2 = g32s(r, 8, 0x1p-55f);
    m.af1 = g32s(r, 16, 0x1p-43f);
    m.af0 = g64s(r, 22, 0x1p-31);
    m.iode = gu(r, 8);
    m.crs = g32s(r, 16, 0x1p-5f);
    m.dn = g32s(r, 16, 0x1p-43f);
    m.m0 = g64s(r, 32, 0x1p-31);
    m.cuc = g32s(r, 16, 0x1p-29f);
    m.e = g64u(r, 32, 0x1p-33);
    m.cus = g32s(r, 16, 0x1p-29f);
    m.sqrt_a = g64u(r, 32, 0x1p-19);
    m.toe = g32u(r, 16, 16.0f);
    m.cic = g32s(r, 16, 0x1p-29f);
    m.omega0 = g64s(r, 32, 0x1p-31);
    m.cis = g32s(r, 16, 0x1p-29f);
    m.i0 = g64s(r, 32, 0x1p-31);
    m.crc = g32s(r, 16, 0x1p-5f);
    m.omega = g64s(r, 32, 0x1p-31);
    m.omegadot = g64s(r, 24, 0x1p-43);
    m.idot = g64s(r, 14, 0x1p-43);
    (void)gu(r, 2);
    m.week = gu(r, 10);
    m.ura = gu(r, 4);
    m.health = gu(r, 6);
    m.tgd = g32s(r, 8, 0x1p-31f);
    m.iodc = gu(r, 10);
    (void)gu(r, 1);
    if (r->bad) return false;
    int64_t week = ge_eph_resolve_week((int64_t)m.week, 10, now);
    lnav_to_eph(&m, GC_QZSS, GE_SRC_QZSS_LNAV, week, now, k);
    return true;
}

/* 1045 (F/NAV) et 1046 (I/NAV). */
static bool dec_gal(rd_t *r, bool inav, ge_epoch now, ge_kepler_eph *k)
{
    uint64_t id = gu(r, 6), week = gu(r, 12), iodnav = gu(r, 10), sisa = gu(r, 8);
    float idot = g32s(r, 14, 0x1p-43f), toc = g32u(r, 14, 60.0f), af2 = g32s(r, 6, 0x1p-59f);
    double af1 = g64s(r, 21, 0x1p-46), af0 = g64s(r, 31, 0x1p-34);
    float crs = g32s(r, 16, 0x1p-5f), dn = g32s(r, 16, 0x1p-43f);
    double m0 = g64s(r, 32, 0x1p-31);
    float cuc = g32s(r, 16, 0x1p-29f);
    double e = g64u(r, 32, 0x1p-33);
    float cus = g32s(r, 16, 0x1p-29f);
    double sqrt_a = g64u(r, 32, 0x1p-19);
    float toe = g32u(r, 14, 60.0f), cic = g32s(r, 16, 0x1p-29f);
    double omega0 = g64s(r, 32, 0x1p-31);
    float cis = g32s(r, 16, 0x1p-29f);
    double i0 = g64s(r, 32, 0x1p-31);
    float crc = g32s(r, 16, 0x1p-5f);
    double omega = g64s(r, 32, 0x1p-31), omegadot = g64s(r, 24, 0x1p-43);
    float bgd_a = g32s(r, 10, 0x1p-32f), bgd_b = 0.0f;
    uint32_t health;
    if (inav) {
        bgd_b = g32s(r, 10, 0x1p-32f);
        uint64_t e5b_hs = gu(r, 2), e5b_dvs = gu(r, 1), e1b_hs = gu(r, 2), e1b_dvs = gu(r, 1);
        (void)gu(r, 2);
        health = (uint32_t)(e5b_hs << 4 | e5b_dvs << 3 | e1b_hs << 1 | e1b_dvs);
    } else {
        uint64_t e5a_hs = gu(r, 2), e5a_dvs = gu(r, 1);
        (void)gu(r, 7);
        health = (uint32_t)(e5a_hs << 1 | e5a_dvs);
    }
    if (r->bad) return false;
    int64_t w = (int64_t)week + GE_GST_WEEK0_GPS;
    memset(k, 0, sizeof *k);
    k->sat = gc_sat_new(GC_GALILEO, (uint8_t)id);
    k->source = inav ? GE_SRC_GAL_INAV : GE_SRC_GAL_FNAV;
    k->iode = (uint32_t)iodnav;
    k->iodc = (uint32_t)iodnav;
    k->toe = ge_eph_near_week(w, (double)toe, now);
    k->toc = ge_eph_near_week(w, (double)toc, now);
    k->sqrt_a = sqrt_a;
    k->e = e;
    k->i0 = i0 * SC;
    k->omega0 = omega0 * SC;
    k->omega = omega * SC;
    k->m0 = m0 * SC;
    k->delta_n = (double)dn * SC;
    k->omega_dot = omegadot * SC;
    k->idot = (double)idot * SC;
    k->cuc = (double)cuc;
    k->cus = (double)cus;
    k->crc = (double)crc;
    k->crs = (double)crs;
    k->cic = (double)cic;
    k->cis = (double)cis;
    k->af0 = af0;
    k->af1 = af1;
    k->af2 = (double)af2;
    k->tgd[0] = (double)bgd_a;
    k->tgd[1] = (double)bgd_b;
    k->ura_index = (uint8_t)sisa;
    k->health = health;
    k->healthy = health == 0;
    return true;
}

static bool dec_1042(rd_t *r, ge_epoch now, ge_kepler_eph *k)
{
    uint64_t id = gu(r, 6), week = gu(r, 13), ura = gu(r, 4);
    double idot = g64s(r, 14, 0x1p-43);
    uint64_t aode = gu(r, 5);
    float toc = g32u(r, 17, 8.0f), a2 = g32s(r, 11, 0x1p-66f);
    double a1 = g64s(r, 22, 0x1p-50), a0 = g64s(r, 24, 0x1p-33);
    uint64_t aodc = gu(r, 5);
    float crs = g32s(r, 18, 0x1p-6f), dn = g32s(r, 16, 0x1p-43f);
    double m0 = g64s(r, 32, 0x1p-31);
    float cuc = g32s(r, 18, 0x1p-31f);
    double e = g64u(r, 32, 0x1p-33);
    float cus = g32s(r, 18, 0x1p-31f);
    double sqrt_a = g64u(r, 32, 0x1p-19);
    float toe = g32u(r, 17, 8.0f), cic = g32s(r, 18, 0x1p-31f);
    double omega0 = g64s(r, 32, 0x1p-31);
    float cis = g32s(r, 18, 0x1p-31f);
    double i0 = g64s(r, 32, 0x1p-31);
    float crc = g32s(r, 18, 0x1p-6f);
    double omega = g64s(r, 32, 0x1p-31), omegadot = g64s(r, 24, 0x1p-43);
    const float r10 = 1.0f / 10000000000.0f;
    float tgd1 = g32s(r, 10, r10), tgd2 = g32s(r, 10, r10);
    uint64_t health = gu(r, 1);
    if (r->bad) return false;
    memset(k, 0, sizeof *k);
    k->sat = gc_sat_new(GC_BEIDOU, (uint8_t)id);
    k->source = GE_SRC_BDS_D1D2;
    k->iode = (uint32_t)aode;
    k->iodc = (uint32_t)aodc;
    /* toe/toc ramenées près de `now` (semaine d'émission ou de toe selon l'émetteur). */
    k->toe = ge_eph_near_week_bdt((int64_t)week, (double)toe, now);
    k->toc = ge_eph_near_week_bdt((int64_t)week, (double)toc, now);
    k->sqrt_a = sqrt_a;
    k->e = e;
    k->i0 = i0 * SC;
    k->omega0 = omega0 * SC;
    k->omega = omega * SC;
    k->m0 = m0 * SC;
    k->delta_n = (double)dn * SC;
    k->omega_dot = omegadot * SC;
    k->idot = idot * SC;
    k->cuc = (double)cuc;
    k->cus = (double)cus;
    k->crc = (double)crc;
    k->crs = (double)crs;
    k->cic = (double)cic;
    k->cis = (double)cis;
    k->af0 = a0;
    k->af1 = a1;
    k->af2 = (double)a2;
    k->tgd[0] = (double)tgd1;
    k->tgd[1] = (double)tgd2;
    k->ura_index = (uint8_t)ura;
    k->health = (uint32_t)health;
    k->healthy = health == 0;
    return true;
}

static bool dec_1020(rd_t *r, ge_epoch now, ge_glo_eph *g)
{
    uint64_t id = gu(r, 6), chan = gu(r, 5);
    (void)gu(r, 1);
    (void)gu(r, 1);
    (void)gu(r, 2);
    uint64_t hh = gu(r, 5), minute = gu(r, 6), demi = gu(r, 1);
    uint64_t eph_health = gu(r, 1);
    (void)gu(r, 1);
    uint16_t tb_min = (uint16_t)(gu(r, 7) * 15);
    double xd = g64sm(r, 24, 0x1p-20), x = g64sm(r, 27, 0x1p-11);
    float xdd = g32sm(r, 5, 0x1p-30f);
    double yd = g64sm(r, 24, 0x1p-20), y = g64sm(r, 27, 0x1p-11);
    float ydd = g32sm(r, 5, 0x1p-30f);
    double zd = g64sm(r, 24, 0x1p-20), z = g64sm(r, 27, 0x1p-11);
    float zdd = g32sm(r, 5, 0x1p-30f);
    (void)gu(r, 1);
    float gamma = g32sm(r, 11, 0x1p-40f);
    (void)gu(r, 2);
    (void)gu(r, 1);
    double tau_n = g64sm(r, 22, 0x1p-30);
    float dtau = g32sm(r, 5, 0x1p-30f);
    uint64_t en = gu(r, 5);
    (void)gu(r, 1);
    (void)gu(r, 4);
    (void)gu(r, 11);
    (void)gu(r, 2);
    (void)gu(r, 1);
    (void)gu(r, 11);
    (void)g64sm(r, 32, 0x1p-31);
    (void)gu(r, 5);
    (void)g64sm(r, 22, 0x1p-30);
    (void)gu(r, 1);
    (void)gu(r, 7);
    if (r->bad) return false;
    memset(g, 0, sizeof *g);
    g->sat = gc_sat_new(GC_GLONASS, (uint8_t)id);
    g->channel = (int8_t)((int)chan - 7);
    g->iode = (uint32_t)((tb_min / 15) & 0x7f);
    if (hh < 24 && minute < 60) g->tk_slot = (uint16_t)(1 + 120 * hh + 2 * minute + demi);
    g->toe = ge_epoch_from_glonass_tod((double)tb_min * 60.0, now, nullptr);
    g->pos[0] = x * 1e3;
    g->pos[1] = y * 1e3;
    g->pos[2] = z * 1e3;
    g->vel[0] = xd * 1e3;
    g->vel[1] = yd * 1e3;
    g->vel[2] = zd * 1e3;
    g->acc[0] = (double)xdd * 1e3;
    g->acc[1] = (double)ydd * 1e3;
    g->acc[2] = (double)zdd * 1e3;
    g->taun = tau_n;
    g->gamn = (double)gamma;
    g->dtaun = (double)dtau;
    g->age_days = (uint32_t)en;
    g->healthy = eph_health == 0;
    return true;
}

int ge_eph_from_rtcm(const uint8_t *payload, size_t len, ge_epoch now, ge_ephemeris *out)
{
    if (!out || (!payload && len)) return GC_ERR_NULL;
    /* rtcm-rs : sans au moins deux octets, pas de numéro de message (Message::Empty). */
    if (len < 2) return GC_NONE;
    unsigned num = (unsigned)payload[0] << 4 | (unsigned)payload[1] >> 4;
    rd_t r;
    gc_br_init(&r.br, payload, len);
    r.bad = false;
    (void)gc_br_skip(&r.br, 12);
    ge_ephemeris e;
    memset(&e, 0, sizeof e);
    bool ok;
    switch (num) {
    case 1019: ok = dec_1019(&r, now, &e.k); break;
    case 1044: ok = dec_1044(&r, now, &e.k); break;
    case 1045: ok = dec_gal(&r, false, now, &e.k); break;
    case 1046: ok = dec_gal(&r, true, now, &e.k); break;
    case 1042: ok = dec_1042(&r, now, &e.k); break;
    case 1020:
        e.glonass = true;
        ok = dec_1020(&r, now, &e.g);
        break;
    default: ok = false; break;
    }
    if (!ok) return GC_NONE;
    *out = e;
    return GC_OK;
}

/* ---- to_rtcm -------------------------------------------------------------------------------- */
/* Angle en demi-cercles dans [−1, 1) : `(a / SC + 1.0).rem_euclid(2.0) - 1.0`. */
static double wrap(double a)
{
    double r = fmod(a / SC + 1.0, 2.0);
    if (r < 0.0) r = r + 2.0;
    return r - 1.0;
}

/* Charge utile : octets entiers du message (dernier octet complété par des zéros). */
static int finish(const uint8_t *buf, const gc_bitwriter *w, uint8_t *out, size_t cap, size_t *out_len)
{
    size_t n = gc_bw_len_bytes(w);
    if (out_len) *out_len = n;
    if (cap < n || !out) return GC_ERR_BUF;
    memcpy(out, buf, n);
    return GC_OK;
}

int ge_eph_to_rtcm(const ge_kepler_eph *e, uint8_t *out, size_t cap, size_t *out_len)
{
    if (!e || (!out && cap)) return GC_ERR_NULL;
    if (e->sat.sys != GC_GPS && e->sat.sys != GC_GALILEO && e->sat.sys != GC_BEIDOU) return GC_NONE;
    uint8_t buf[GE_EPH_RTCM_MAX_LEN];
    memset(buf, 0, sizeof buf);
    gc_bitwriter w;
    gc_bw_init(&w, buf, sizeof buf);
    int64_t toe_w;
    double toe_s, toc_s;
    ge_epoch_to_gps(e->toe, &toe_w, &toe_s);
    ge_epoch_to_gps(e->toc, nullptr, &toc_s);
    if (e->sat.sys == GC_GPS) {
        gc_bw_u(&w, 1019, 12);
        gc_bw_u(&w, e->sat.prn, 6);
        gc_bw_u(&w, (uint16_t)(toe_w % 1024), 10);
        gc_bw_u(&w, e->ura_index, 4);
        gc_bw_u(&w, 1, 2);
        p64s(&w, e->idot / SC, 0x1p-43, 16, 14);
        gc_bw_u(&w, (uint8_t)e->iode, 8);
        p32u(&w, (float)toc_s, 16.0f, 16, 16);
        p32s(&w, (float)e->af2, 0x1p-55f, 8, 8);
        p32s(&w, (float)e->af1, 0x1p-43f, 16, 16);
        p64s(&w, e->af0, 0x1p-31, 32, 22);
        gc_bw_u(&w, (uint16_t)e->iodc, 10);
        p32s(&w, (float)e->crs, 0x1p-5f, 16, 16);
        p32s(&w, (float)(e->delta_n / SC), 0x1p-43f, 16, 16);
        p64s(&w, wrap(e->m0), 0x1p-31, 32, 32);
        p32s(&w, (float)e->cuc, 0x1p-29f, 16, 16);
        p64u(&w, e->e, 0x1p-33, 32, 32);
        p32s(&w, (float)e->cus, 0x1p-29f, 16, 16);
        p64u(&w, e->sqrt_a, 0x1p-19, 32, 32);
        p32u(&w, (float)toe_s, 16.0f, 16, 16);
        p32s(&w, (float)e->cic, 0x1p-29f, 16, 16);
        p64s(&w, wrap(e->omega0), 0x1p-31, 32, 32);
        p32s(&w, (float)e->cis, 0x1p-29f, 16, 16);
        p64s(&w, wrap(e->i0), 0x1p-31, 32, 32);
        p32s(&w, (float)e->crc, 0x1p-5f, 16, 16);
        p64s(&w, wrap(e->omega), 0x1p-31, 32, 32);
        p64s(&w, e->omega_dot / SC, 0x1p-43, 32, 24);
        p32s(&w, (float)e->tgd[0], 0x1p-31f, 8, 8);
        gc_bw_u(&w, (uint8_t)e->health, 6);
        gc_bw_u(&w, 0, 1);
        gc_bw_u(&w, 0, 1);
    } else if (e->sat.sys == GC_GALILEO) {
        gc_bw_u(&w, 1046, 12);
        gc_bw_u(&w, e->sat.prn, 6);
        gc_bw_u(&w, (uint16_t)gc_wrap_sub(toe_w, GE_GST_WEEK0_GPS), 12);
        gc_bw_u(&w, (uint16_t)e->iode, 10);
        gc_bw_u(&w, e->ura_index, 8);
        p32s(&w, (float)(e->idot / SC), 0x1p-43f, 16, 14);
        p32u(&w, (float)toc_s, 60.0f, 16, 14);
        p32s(&w, (float)e->af2, 0x1p-59f, 8, 6);
        p64s(&w, e->af1, 0x1p-46, 32, 21);
        p64s(&w, e->af0, 0x1p-34, 32, 31);
        p32s(&w, (float)e->crs, 0x1p-5f, 16, 16);
        p32s(&w, (float)(e->delta_n / SC), 0x1p-43f, 16, 16);
        p64s(&w, wrap(e->m0), 0x1p-31, 32, 32);
        p32s(&w, (float)e->cuc, 0x1p-29f, 16, 16);
        p64u(&w, e->e, 0x1p-33, 32, 32);
        p32s(&w, (float)e->cus, 0x1p-29f, 16, 16);
        p64u(&w, e->sqrt_a, 0x1p-19, 32, 32);
        p32u(&w, (float)toe_s, 60.0f, 16, 14);
        p32s(&w, (float)e->cic, 0x1p-29f, 16, 16);
        p64s(&w, wrap(e->omega0), 0x1p-31, 32, 32);
        p32s(&w, (float)e->cis, 0x1p-29f, 16, 16);
        p64s(&w, wrap(e->i0), 0x1p-31, 32, 32);
        p32s(&w, (float)e->crc, 0x1p-5f, 16, 16);
        p64s(&w, wrap(e->omega), 0x1p-31, 32, 32);
        p64s(&w, e->omega_dot / SC, 0x1p-43, 32, 24);
        p32s(&w, (float)e->tgd[0], 0x1p-32f, 16, 10);
        p32s(&w, (float)e->tgd[1], 0x1p-32f, 16, 10);
        gc_bw_u(&w, (uint8_t)((e->health >> 4) & 3), 2);
        gc_bw_u(&w, (uint8_t)((e->health >> 3) & 1), 1);
        gc_bw_u(&w, (uint8_t)((e->health >> 1) & 3), 2);
        gc_bw_u(&w, (uint8_t)(e->health & 1), 1);
        gc_bw_u(&w, 0, 2);
    } else {
        int64_t bw;
        double btoe, btoc;
        ge_epoch_to_bdt(e->toe, &bw, &btoe);
        ge_epoch_to_bdt(e->toc, nullptr, &btoc);
        const float r10 = 1.0f / 10000000000.0f;
        gc_bw_u(&w, 1042, 12);
        gc_bw_u(&w, e->sat.prn, 6);
        gc_bw_u(&w, (uint16_t)bw, 13);
        gc_bw_u(&w, e->ura_index, 4);
        p64s(&w, e->idot / SC, 0x1p-43, 16, 14);
        gc_bw_u(&w, (uint8_t)e->iode, 5);
        p32u(&w, (float)btoc, 8.0f, 32, 17);
        p32s(&w, (float)e->af2, 0x1p-66f, 16, 11);
        p64s(&w, e->af1, 0x1p-50, 32, 22);
        p64s(&w, e->af0, 0x1p-33, 32, 24);
        gc_bw_u(&w, (uint8_t)e->iodc, 5);
        p32s(&w, (float)e->crs, 0x1p-6f, 32, 18);
        p32s(&w, (float)(e->delta_n / SC), 0x1p-43f, 16, 16);
        p64s(&w, wrap(e->m0), 0x1p-31, 32, 32);
        p32s(&w, (float)e->cuc, 0x1p-31f, 32, 18);
        p64u(&w, e->e, 0x1p-33, 32, 32);
        p32s(&w, (float)e->cus, 0x1p-31f, 32, 18);
        p64u(&w, e->sqrt_a, 0x1p-19, 32, 32);
        p32u(&w, (float)btoe, 8.0f, 32, 17);
        p32s(&w, (float)e->cic, 0x1p-31f, 32, 18);
        p64s(&w, wrap(e->omega0), 0x1p-31, 32, 32);
        p32s(&w, (float)e->cis, 0x1p-31f, 32, 18);
        p64s(&w, wrap(e->i0), 0x1p-31, 32, 32);
        p32s(&w, (float)e->crc, 0x1p-6f, 32, 18);
        p64s(&w, wrap(e->omega), 0x1p-31, 32, 32);
        p64s(&w, e->omega_dot / SC, 0x1p-43, 32, 24);
        p32s(&w, (float)e->tgd[0], r10, 16, 10);
        p32s(&w, (float)e->tgd[1], r10, 16, 10);
        gc_bw_u(&w, (uint8_t)e->health, 1);
    }
    return finish(buf, &w, out, cap, out_len);
}

int ge_eph_to_rtcm_glonass(const ge_glo_eph *g, uint8_t *out, size_t cap, size_t *out_len)
{
    if (!g || (!out && cap)) return GC_ERR_NULL;
    double tod = ge_epoch_to_glonass_tod(g->toe, nullptr);
    uint16_t tb_min = gc_f64_as_u16(round(tod / 60.0));
    uint8_t tk_h = gc_f64_as_u8(floor(tod / 3600.0));
    uint8_t tk_min = gc_f64_as_u8(floor(fmod(tod, 3600.0) / 60.0));
    uint8_t tk_s = gc_f64_as_u8(floor(fmod(tod, 60.0) / 30.0) * 30.0);
    ge_civil c = ge_epoch_to_utc(g->toe, nullptr);
    uint16_t n4 = (uint16_t)gc_wrap_add(gc_wrap_mul(gc_wrap_sub(c.y, 1992) / 4, 4), 1992);
    /* DF040 (biais −7) et DF134 (biais 1992) : en dessous, rtcm-rs refuse (OutOfRange). */
    if (g->channel < -7 || n4 < 1992) return GC_NONE;
    uint8_t buf[GE_EPH_RTCM_MAX_LEN];
    memset(buf, 0, sizeof buf);
    gc_bitwriter w;
    gc_bw_init(&w, buf, sizeof buf);
    gc_bw_u(&w, 1020, 12);
    gc_bw_u(&w, g->sat.prn, 6);
    gc_bw_u(&w, (uint8_t)((uint8_t)g->channel + 7u), 5); /* i8 − (−7) à repli, puis `as u8` */
    gc_bw_u(&w, 0, 1);
    gc_bw_u(&w, 0, 1);
    gc_bw_u(&w, 0, 2);
    gc_bw_u(&w, tk_h, 5);
    gc_bw_u(&w, tk_min, 6);
    gc_bw_u(&w, (uint8_t)(tk_s / 30), 1);
    gc_bw_u(&w, g->healthy ? 0 : 1, 1);
    gc_bw_u(&w, 0, 1);
    gc_bw_u(&w, (uint8_t)(tb_min / 15), 7);
    for (int i = 0; i < 3; i++) {
        p64sm(&w, g->vel[i] * 1e-3, 0x1p-20, 32, 24);
        p64sm(&w, g->pos[i] * 1e-3, 0x1p-11, 32, 27);
        p32sm(&w, (float)(g->acc[i] * 1e-3), 0x1p-30f, 8, 5);
    }
    gc_bw_u(&w, 0, 1);
    p32sm(&w, (float)g->gamn, 0x1p-40f, 16, 11);
    gc_bw_u(&w, 0, 2);
    gc_bw_u(&w, 0, 1);
    p64sm(&w, g->taun, 0x1p-30, 32, 22);
    p32sm(&w, (float)g->dtaun, 0x1p-30f, 8, 5);
    gc_bw_u(&w, (uint8_t)g->age_days, 5);
    gc_bw_u(&w, 0, 1);
    gc_bw_u(&w, 0, 4);
    gc_bw_u(&w, 0, 11);
    gc_bw_u(&w, 0, 2);
    gc_bw_u(&w, 0, 1);
    gc_bw_u(&w, 0, 11);
    p64sm(&w, 0.0, 0x1p-31, 32, 32);
    gc_bw_u(&w, (uint8_t)((n4 - 1992) / 4), 5);
    p64sm(&w, 0.0, 0x1p-30, 32, 22);
    gc_bw_u(&w, 0, 1);
    gc_bw_u(&w, 0, 7);
    return finish(buf, &w, out, cap, out_len);
}
