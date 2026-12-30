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
    check("antiméridien",
          "% RTKPOST\n% latitude(deg) longitude(deg) height(m)\n"
          "2026/12/01 00:00:00 16.25 179.9999999 20 1\n"
          "2026/12/01 00:01:00 16.25 -179.9999997 22 1\n"
          "2026/12/01 00:02:00 15 170 200 2",
          true, 16.25, -179.9999999, 21, false);
    check("antiméridien trajet inverse",
          "% RTKPOST\n% latitude(deg) longitude(deg) height(m)\n"
          "2026/12/01 00:00:00 16.25 -179.9999999 20 2\n"
          "2026/12/01 00:01:00 16.25 179.9999997 22 2",
          true, 16.25, 179.9999999, 21, false);
    check("longitudes dispersées",
          "% RTKPOST\n% latitude(deg) longitude(deg) height(m)\n"
          "2026/12/01 00:00 16 -179 20 1\n2026/12/01 00:01 16 0 20 1\n2026/12/01 00:02 16 179 20 1",
          false, 0, 0, 0, false);
    check("longitudes dispersées dans un autre ordre",
          "% RTKPOST\n% latitude(deg) longitude(deg) height(m)\n"
          "2026/12/01 00:01 16 0 20 1\n2026/12/01 00:02 16 179 20 1\n2026/12/01 00:00 16 -179 20 1",
          false, 0, 0, 0, false);
    check("longitude non numérique", "% RTKPOST\n% latitude(deg) longitude(deg) height(m)\n2026/12/01 00:00 16 nan 20 1",
          false, 0, 0, 0, false);
    check("longitude hors limites", "% RTKPOST\n% latitude(deg) longitude(deg) height(m)\n2026/12/01 00:00 16 181 20 1",
          false, 0, 0, 0, false);
    check("moyenne cartésienne",
          "% RTKPOST\n% x-ecef(m) y-ecef(m) z-ecef(m)\n"
          "2026/12/01 00:00:00 6378147 1800 0 1\n"
          "2026/12/01 00:01:00 6378147 -1800 0 1",
          true, 0, 0, 10, false);
    check("même ligne","Latitude: 48.5 N Longitude: 2.5 E\nEll. height: 170.5",true,48.5,2.5,170.5,false);
    check("ell abrégé","Lat: 48\nLon: 2\nHauteur ell.: 170.5",true,48,2,170.5,false);
    check("ell isolé","Lat: 48\nLon: 2\nh ell: 170.5",true,48,2,170.5,false);
    check("sigma","Lat: 48\nLon: 2\nEllipsoidal height (m): 170.5 sigma 0.01",true,48,2,170.5,false);
    check("Nord Ouest","Lat: 48.5 Nord\nLongitude: 2° 15' 00.0\" Ouest\nHELL: 100",true,48.5,-2.25,100,false);
    check("South West","Lat: 33° 30' South\nLon: 70° 15' West\nHELL: 10",true,-33.5,-70.25,10,false);
    check("Sud Est","Lat: 48 Sud\nLon: 2 Est\nHELL: 10",true,-48,2,10,false);
    check("North East","Lat: 48 North\nLon: 2 East\nHELL: 10",true,48,2,10,false);
    check("avant","Lat: 48\nLongitude Ouest: 4.2\nHELL: 10",true,48,-4.2,10,false);
    check("sens incompatibles","Lat: 48 South Nord\nLon: 2\nHELL: 10",false,0,0,0,false);
    check("Nord contradictoire","Lat: -48 Nord\nLon: 2\nHELL: 10",false,0,0,0,false);
    check("North contradictoire","Lat: -48 North\nLon: 2\nHELL: 10",false,0,0,0,false);
    check("Est contradictoire","Lat: 48\nLon: -2 Est\nHELL: 10",false,0,0,0,false);
    check("East contradictoire","Lat: 48\nLon: -2 East\nHELL: 10",false,0,0,0,false);
    check("mots","Lat: 48 seconde\nLon: 2 Ouestin\nHELL: 10",false,0,0,0,false);
    check("géoid","Lat: 48\nLon: 2\nSeparation geoide-ellipsoide: 47.2\nHauteur ellipsoidale: 170.5",true,48,2,170.5,false);
    check("écart","Lat: 48\nLon: 2\nÉcart géoïde-ellipsoïde: 47.2\nHELL: 170.5",true,48,2,170.5,false);
    check("sigma avant","Lat: 48\nLon: 2\nEllipsoidal height sigma (m): 0.012\nEllipsoidal height: 170.5",true,48,2,170.5,false);
    check("antenne","Lat: 48\nLon: 2\nHauteur ellipsoidale antenne: 170.5",true,48,2,170.5,false);
    check("trop haut","Lat: 48\nLon: 2\nHELL: 9000.01",false,0,0,0,false);
    check("trop bas","Lat: 48\nLon: 2\nHELL: -500.01",false,0,0,0,false);
    check("limites","Lat: 48\nLon: 2\nHELL: -501\nHELL: 9000",true,48,2,9000,false);
    check("mélange","ETRS89 ETRF2014 ETRF2020\nLat: 48\nLon: 2\nHELL: 10",true,0,0,0,true);

    check("unité du libellé","Latitude (degrés): 48.5\nLongitude (degrés) : 2 15 10 O\nHELL: 10",true,48.5,-(2+15.0/60+10.0/3600),10,false);
    check("degrés","Lat: 48.5 degrés Nord\nLon: 2.25 degrés Est\nHELL: 1",true,48.5,2.25,1,false);
    check("secondes en s","Lat: 48 deg 30 min 10 s\nLon: 2\nHELL: 10",true,48.5+10.0/3600,2,10,false);
    check("moins PDF","Lat: 48.5 degrés\nLon: −2.25\nHauteur ellipsoïdale: −12.5",true,48.5,-2.25,-12.5,false);
    check("demi-cadratin","Lat: 48\nLon: –2.25\nHELL: 10",true,48,-2.25,10,false);
    check("moins séparé","Lat: 48\nLon: - 2.25\nHELL: 10",false,0,0,0,false);
    check("repère du libellé","Latitude (WGS 84): 48° 30' 10\" N\nWest longitude: 70.25\nHELL: 0",true,48.5+10.0/3600,-70.25,0,false);
    check("inversées","Longitude: 2° Latitude: 48.5°\nHELL: 3",true,48.5,2,3,false);
    check("noms","Ellipsoïde: IAG GRS 1980\nEllipsoid: WGS 84\nLat: 48\nLon: 2\nEllipsoidal height std dev: 0.012\nHauteur ellipsoïdale: 170.5",true,48,2,170.5,false);
    check("Toulon","Station: Toulon 1\nLat: 48\nHELL: 9",false,0,0,0,false);
    check("calcul","Calculated with 24 satellites\nLon: 2\nHELL: 3",false,0,0,0,false);
    check("longueur","Lat: 48\nLongueur de la session: 24 h\nHELL: 3",false,0,0,0,false);
    const char *invalid[]={"2.25 degW","2.25 Western","2.25 Oeste","2.25 W E","2.25 1","2.25?","2.25-","2!","1.2.3","2 15 1 4"};
    for (size_t j=0;j<sizeof invalid/sizeof *invalid;j++) {
        char buf[192]; st_pr_parsed p; const char *err;
        snprintf(buf,sizeof buf,"Lat: 48\nLon: %s\nHELL: 10",invalid[j]);
        st_pr_status r=st_pr_parse(buf,strlen(buf),&p,&err);
        if(r!=ST_PR_ERR || !err || !strstr(err,invalid[j]) || !strstr(err,"saisissez la position")) errors++;
        if(r==ST_PR_OK) st_pr_free(&p);
    }
    const char *incomplete[]={"ELL HGT: 1,234.567 m","HELL: 1 234,567 m","Ellipsoidal height (ft): 557.7",
        "HELL: 557.7 feet","HELL: 557.7 pieds","HELL: 170\nHELL: 171",
        "% RTKPOST\n% (lat/lon/height=WGS84/geodetic, Q=1)\n2026/12/01 00:00 48 2 123.4 1"};
    for(size_t j=0;j<sizeof incomplete/sizeof *incomplete;j++) {
        char buf[220];st_pr_parsed p;const char *err;
        snprintf(buf,sizeof buf,"Lat: 48\nLon: 2\n%s",incomplete[j]);
        if(st_pr_parse(buf,strlen(buf),&p,&err)!=ST_PR_OK){errors++;continue;}
        if(!p.missing_height||p.has_llh||p.has_ecef||p.has_arp_llh||p.llh[0]!=48||p.llh[1]!=2)errors++;
        st_pr_free(&p);
    }
    check("repères incompatibles","WGS 84 ITRF2020 ETRS89\nLat: 48\nLon: 2\nHELL: 170.5",true,0,0,0,true);
    check("hauteur explicite valide","ITRF2020 WGS 84\nLat: 48\nLon: 2\nHELL = 170.5\nheight: 99.9",true,48,2,170.5,false);
    check("hauteur hors plage","Lat: 48\nLon: 2\nHELL = 4568817.02249751170.5",false,0,0,0,false);
    check("deux latitudes","Lat: 48\nLat: 45.5\nLon: 2\nHELL: 170",false,0,0,0,false);
    const char *pairs[][2]={{"ETRS89 (ETRF2014)","ETRF2014"},{"WGS84 (ITRF2020)","ITRF2020"},
                            {"ETRS89 ETRF2020","ETRF2020"},{"ETRS89 ETRF2000","ETRF2000"}};
    for(size_t j=0;j<4;j++) {
        char buf[192];
        snprintf(buf,sizeof buf,"%s\nLat: 48\nLon: 2\nHELL: -500",pairs[j][0]);
        st_pr_parsed p;
        const char *err;
        bool ok=st_pr_parse(buf,strlen(buf),&p,&err)==ST_PR_OK && p.frame.some &&
                !strcmp(p.frame.s.s,pairs[j][1]) && p.has_llh && p.llh[2]==-500;
        printf("%s %s\n", pairs[j][0], ok ? "OK" : "ECHEC");
        if(!ok) errors++;
        st_pr_free(&p);
    }
    const char *special[]={"ITRF2020 WGS 84\nLat: 48\nLon: 2\nheight: 99.9","Lat: 48\nLon: 2\nHELL = 9001\nheight: 99.9"};
    for (size_t j=0;j<2;j++) {
        st_pr_parsed p; const char *err;
        if(st_pr_parse(special[j],strlen(special[j]),&p,&err)!=ST_PR_OK){errors++;continue;}
        if(!p.missing_height || p.has_llh || p.has_ecef || p.llh[0]!=48 || p.llh[1]!=2 ||
           (!j && (!p.frame.some || strcmp(p.frame.s.s,"ITRF2020")))) errors++;
        st_pr_free(&p);
    }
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
