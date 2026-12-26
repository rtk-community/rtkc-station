/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_position_report.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int errors;
static void check(const char *id, const char *report, bool valid, double lat, double lon, double height, bool unframed)
{
    st_pr_parsed p;
    const char *error;
    st_pr_status r = st_pr_parse(report, strlen(report), &p, &error);
    bool ok = valid ? r == ST_PR_OK : r == ST_PR_ERR;
    if (r == ST_PR_OK) {
        if (unframed) ok = ok && !p.frame.some;
        else ok = ok && p.has_llh && fabs(p.llh[0] - lat) < 1e-8 && fabs(p.llh[1] - lon) < 1e-8 &&
                  fabs(p.llh[2] - height) < 1e-5;
        st_pr_free(&p);
    }
    printf("%s %s\n", id, ok ? "OK" : "ECHEC");
    if (!ok) errors++;
}

int main(void)
{
    check("hauteur", "Lat: 48\nLon: 2\nHauteur antenne: 1.5\nHauteur ellipsoïdale: 170.5", true, 48, 2, 170.5, false);
    check("sans hauteur", "Lat: 48\nLon: 2\nHauteur antenne: 1.5", false, 0, 0, 0, false);
    check("ouest", "Lat: 48.5 sigma\nLon: 2.5O\nHELL: 21", true, 48.5, -2.5, 21, false);
    check("sud", "Lat: S48.5\nLon: W 2.5\nHELL: 21", true, -48.5, -2.5, 21, false);
    check("secondes", "Lat: 48 30 0 sec N\nLon: 2 0 0 E\nHELL: 21", true, 48.5, 2, 21, false);
    check("minutes", "Lat: 48° 37.51453' N\nLon: 2° 15' E\nHELL: 21", true, 48 + 37.51453/60, 2.25, 21, false);
    check("sens contradictoire", "Lat: -48 N\nLon: 2 E\nHELL: 21", false, 0, 0, 0, false);
    check("unité", "Lat: 48° 65' N\nLon: 2 E\nHELL: 21", false, 0, 0, 0, false);
    check("repères", "ITRF2020\nX=4100000\nY=310000\nZ=4800000\nETRS89\nX=4100001\nY=310001\nZ=4800001", true, 0,0,0,true);
    check("ligne de base", "% RTKPOST\n% e-baseline(m) n-baseline(m) u-baseline(m)\n2026/12/01 00:00 1 2 3 1", false,0,0,0,false);
    check("dms", "% RTKPOST\n% latitude(d'\") longitude(d'\") height(m)\n2026/12/01 00:00 48 30 0 2 0 0 20 1", false,0,0,0,false);
    check("degrés", "% RTKPOST\n% latitude(deg) longitude(deg) height(m)\n2026/12/01 00:00 48 2 3 1", true,48,2,3,false);
    check("même ligne","Latitude: 48.5 N Longitude: 2.5 E\nEll. height: 170.5",true,48.5,2.5,170.5,false);
    check("ell abrégé","Lat: 48\nLon: 2\nHauteur ell.: 170.5",true,48,2,170.5,false);
    check("ell isolé","Lat: 48\nLon: 2\nh ell: 170.5",true,48,2,170.5,false);
    check("sigma","Lat: 48\nLon: 2\nEllipsoidal height (m): 170.5 sigma 0.01",true,48,2,170.5,false);
    const char *names[]={"ITRF2020 (IGS20)","ITRF2014 IGb14","RGF93 v2b (ETRS89)","RGF93 ETRF2000"};
    for(size_t j=0;j<4;j++){
        char buf[192];
        snprintf(buf,sizeof buf,"%s\nLat: 48\nLon: 2\n%s: 100",names[j],j%2?"Hauteur":"Height");
        st_pr_parsed p;
        const char *err;
        if(st_pr_parse(buf,strlen(buf),&p,&err)!=ST_PR_OK) {errors++; continue;}
        if(!p.frame.some || !p.missing_height || p.has_llh || p.has_ecef ||
           p.llh[0]!=48 || p.llh[1]!=2 || !p.n_warnings) errors++;
        st_pr_free(&p);
    }
    return errors ? 1 : 0;
}
