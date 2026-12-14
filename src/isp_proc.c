/* isp_proc.c - read-only parser for /proc/umap/isp (Hi3519V101 V1.0.4.0 format) */
#include "isp_proc.h"
#include "util.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define MAXL 400

static int split_ws(char *s, char **tok, int max)
{
    int n = 0;
    while (*s && n < max) {
        while (c_isspace((unsigned char)*s)) s++;
        if (!*s) break;
        tok[n++] = s;
        while (*s && !c_isspace((unsigned char)*s)) s++;
        if (*s) *s++ = 0;
    }
    return n;
}

/* fixed 8-character columns (the proc printer uses %8d and glues wide values) */
static long col8(const char *line, int idx)
{
    size_t len = strlen(line);
    if ((size_t)idx * 8 >= len) return -1;
    char f[9];
    memcpy(f, line + idx * 8, 8);
    f[8] = 0;
    long v;
    return parse_long(str_trim(f), &v) ? -1 : v;
}

int isp_proc_read(const char *path, isp_proc_t *p)
{
    static char buf[65536];
    memset(p, 0, sizeof *p);
    if (read_file(path ? path : "/proc/umap/isp", buf, sizeof buf) < 0) return -1;
    char *lines[MAXL];
    int nl = 0;
    for (char *s = buf; *s && nl < MAXL;) {
        lines[nl++] = s;
        char *e = strchr(s, '\n');
        if (!e) break;
        *e = 0;
        s = e + 1;
    }
    char tmp[512], *tok[32];
    for (int i = 0; i + 1 < nl; i++) {
        const char *h = lines[i];
        if (strstr(h, "IspDev") && strstr(h, "IntCnt") && !p->ok) {
            strlcpy_s(tmp, lines[i + 1], sizeof tmp);
            if (split_ws(tmp, tok, 32) >= 2 && !parse_long(tok[1], &p->int_cnt)) p->ok = 1;
        } else if (strstr(h, "Again") && strstr(h, "SysGain") && strstr(h, "Line")) {
            strlcpy_s(tmp, lines[i + 1], sizeof tmp);
            if (split_ws(tmp, tok, 32) >= 6) {
                p->again = atol(tok[0]); p->dgain = atol(tok[1]); p->ispdg = atol(tok[2]);
                p->sysgain = atol(tok[3]); p->iso = atol(tok[4]); p->line = atol(tok[5]);
            }
        } else if (strstr(h, "Comp") && strstr(h, "EVbias")) {
            strlcpy_s(tmp, lines[i + 1], sizeof tmp);
            if (split_ws(tmp, tok, 32) >= 8) {
                p->comp = atol(tok[0]); p->evbias = atol(tok[1]); p->speed = atol(tok[4]);
                p->tole = atol(tok[5]); p->fps = atof(tok[7]);
            }
        } else if (strstr(h, "MaxLine") && strstr(h, "MaxAgT")) {
            const char *v = lines[i + 1];
            p->max_line = col8(v, 0); p->max_line_t = col8(v, 1); p->max_ag_t = col8(v, 2);
            p->max_dg_t = col8(v, 3); p->max_idg_t = col8(v, 4); p->max_sg_t = col8(v, 5);
        } else if (strstr(h, "AnFlick") && strstr(h, "GainTh")) {
            strlcpy_s(tmp, lines[i + 1], sizeof tmp);
            if (split_ws(tmp, tok, 32) >= 7) { p->anflick = atol(tok[4]); p->slowmod = atol(tok[5]); p->gain_th = atol(tok[6]); }
        } else if (strstr(h, "NodeId") && strstr(h, "IntTime") && strstr(h, "AGain") && !p->nodes) {
            for (int j = i + 1; j < nl && p->nodes < 16; j++) {
                strlcpy_s(tmp, lines[j], sizeof tmp);
                int n = split_ws(tmp, tok, 32);
                if (n < 5 || !c_isdigit((unsigned char)tok[0][0])) break;
                for (int k = 0; k < 5; k++) p->node[p->nodes][k] = atol(tok[k]);
                p->nodes++;
            }
        }
    }
    return p->ok ? 0 : -1;
}
