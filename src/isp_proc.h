/* isp_proc.h - parse /proc/umap/isp (read-only) */
#ifndef AE_ISP_PROC_H
#define AE_ISP_PROC_H

typedef struct {
    int ok;
    long int_cnt;                     /* DRV INFO IntCnt */
    long again, dgain, ispdg, sysgain, iso, line;
    long comp, evbias, speed, tole;
    double fps;
    long max_line, max_line_t, max_ag_t, max_dg_t, max_idg_t, max_sg_t;
    long anflick, slowmod, gain_th;
    int  nodes;
    long node[16][5];                 /* NodeId IntTime AGain DGain IspDGain */
} isp_proc_t;

/* path NULL = /proc/umap/isp.  Returns 0 if IntCnt was found. */
int isp_proc_read(const char *path, isp_proc_t *p);
/* split glued columns like "MaxLineMaxLineT" by fixed 8-char fields */
#endif
