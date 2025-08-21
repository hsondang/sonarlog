#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <signal.h>
#include <unistd.h>

typedef struct {
    unsigned long long user, nice, system, idle, iowait, irq, softirq, steal, guest, guest_nice;
} CpuTimes;

static volatile sig_atomic_t keep_running = 1;
static void handle_sigint(int sig){ (void)sig; keep_running = 0; }

/* ---------------- CPU helpers ---------------- */
static int read_cpu_times(CpuTimes **out, int *ncpus) {
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return -1;
    char *line=NULL; size_t cap=0; int count=-1;
    while (getline(&line,&cap,f) != -1) {
        if (strncmp(line,"cpu",3)==0) {
            char c3=line[3];
            if (c3==' ' || (c3>='0' && c3<='9')) count++;
            else break;
        } else break;
    }
    if (count<0) { free(line); fclose(f); return -1; }
    rewind(f);
    CpuTimes *arr=(CpuTimes*)calloc((size_t)(count+1), sizeof(CpuTimes));
    int idx=0;
    while (idx<=count && getline(&line,&cap,f) != -1) {
        if (strncmp(line,"cpu",3)!=0) break;
        char label[16]={0}; CpuTimes t={0};
        sscanf(line,"%15s %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
               label,&t.user,&t.nice,&t.system,&t.idle,&t.iowait,&t.irq,&t.softirq,&t.steal,&t.guest,&t.guest_nice);
        arr[idx++]=t;
        if (idx>count) break;
    }
    free(line); fclose(f);
    *out=arr; *ncpus=count;
    return 0;
}
static inline unsigned long long active(const CpuTimes *t){
    return t->user+t->nice+t->system+t->irq+t->softirq+t->steal;
}
static inline unsigned long long total(const CpuTimes *t){
    return active(t)+t->idle+t->iowait;
}
static void iso_timestamp(char *buf, size_t len){
    struct timespec ts; clock_gettime(CLOCK_REALTIME,&ts);
    struct tm tm; localtime_r(&ts.tv_sec,&tm);
    int ms=(int)(ts.tv_nsec/1000000);
    snprintf(buf,len,"%04d-%02d-%02dT%02d:%02d:%02d.%03d",
             tm.tm_year+1900,tm.tm_mon+1,tm.tm_mday,
             tm.tm_hour,tm.tm_min,tm.tm_sec,ms);
}
/* avg CPU freq (GHz) */
static double read_avg_freq_ghz(void){
    FILE *f=NULL; unsigned long long khz=0;
    f=fopen("/sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq","r");
    if (!f) f=fopen("/sys/devices/system/cpu/cpufreq/policy0/cpuinfo_cur_freq","r");
    if (f){ if (fscanf(f,"%llu",&khz)==1){ fclose(f); return (double)khz/1e6; } fclose(f); }
    f=fopen("/proc/cpuinfo","r");
    if (!f) return 0.0;
    char *line=NULL; size_t cap=0; double mhz=0.0;
    while (getline(&line,&cap,f)!=-1){
        if (strncmp(line,"cpu MHz",7)==0){ char *p=strchr(line,':'); if (p) mhz=atof(p+1); break; }
    }
    free(line); fclose(f);
    return mhz/1000.0;
}
static int read_loadavg(double *l1,double *l5,double *l15){
    FILE *f=fopen("/proc/loadavg","r"); if (!f) return -1;
    int ok=fscanf(f,"%lf %lf %lf",l1,l5,l15); fclose(f);
    return (ok==3)?0:-1;
}

/* ---------------- Memory helpers ---------------- */
typedef struct {
    long long mem_total_kb, mem_avail_kb;
    long long swap_total_kb, swap_free_kb;
} MemInfo;

static int read_meminfo(MemInfo *mi){
    FILE *f = fopen("/proc/meminfo","r");
    if (!f) return -1;
    char key[64]; long long val; char unit[16];
    mi->mem_total_kb = mi->mem_avail_kb = mi->swap_total_kb = mi->swap_free_kb = -1;
    while (fscanf(f, "%63[^:]: %lld %15s\n", key, &val, unit) == 3){
        if (!strcmp(key,"MemTotal"))      mi->mem_total_kb = val;
        else if (!strcmp(key,"MemAvailable")) mi->mem_avail_kb = val;
        else if (!strcmp(key,"SwapTotal")) mi->swap_total_kb = val;
        else if (!strcmp(key,"SwapFree"))  mi->swap_free_kb  = val;
        if (mi->mem_avail_kb>=0 && mi->swap_total_kb>=0 && mi->swap_free_kb>=0) break;
    }
    fclose(f);
    return (mi->mem_avail_kb>=0)?0:-1;
}

/* ---------------- main ---------------- */
int main(int argc,char **argv){
    if (argc<3){ fprintf(stderr,"Usage: %s <interval_ms> <output.csv>\n",argv[0]); return 1; }
    int interval_ms=atoi(argv[1]); if (interval_ms<=0) interval_ms=1000;

    FILE *out=fopen(argv[2],"w"); if (!out){ perror("fopen"); return 1; }
    setvbuf(out,NULL,_IOLBF,0);

    signal(SIGINT,handle_sigint); signal(SIGTERM,handle_sigint);

    CpuTimes *prev=NULL,*cur=NULL; int ncpu_prev=0,ncpu_cur=0;
    if (read_cpu_times(&prev,&ncpu_prev)!=0){ fprintf(stderr,"Failed to read /proc/stat\n"); fclose(out); return 1; }

    /* Pre-read meminfo to decide swap header */
    MemInfo mi; read_meminfo(&mi);
    int has_swap = (mi.swap_total_kb > 0);

    /* CSV Header */
    fprintf(out,"timestamp,load1,load5,load15,avg_freq_ghz,");
    fprintf(out,"MemAvailable_kb,MemUsed_kb");
    if (has_swap)
        fprintf(out,",SwapTotal_kb,SwapFree_kb,SwapUsed_kb");
    fprintf(out,",total");
    for (int i=0;i<ncpu_prev;i++) fprintf(out,",cpu%d",i);
    fprintf(out,"\n");

    struct timespec req={ .tv_sec=interval_ms/1000, .tv_nsec=(long)(interval_ms%1000)*1000000L };

    while (keep_running){
        nanosleep(&req,NULL);

        if (read_cpu_times(&cur,&ncpu_cur)!=0) break;

        /* Load averages & freq */
        double l1=0,l5=0,l15=0; read_loadavg(&l1,&l5,&l15);
        double avg_freq=read_avg_freq_ghz();

        /* Memory */
        read_meminfo(&mi);
        long long mem_used_kb = (mi.mem_total_kb>=0 && mi.mem_avail_kb>=0) ? (mi.mem_total_kb - mi.mem_avail_kb) : -1;

        /* If swap exists, compute values; else skip */
        long long swap_used_kb = 0;
        if (has_swap && mi.swap_total_kb>0 && mi.swap_free_kb>=0){
            swap_used_kb = mi.swap_total_kb - mi.swap_free_kb;
        }

        /* CPU topology change check */
        if (ncpu_cur!=ncpu_prev){
            free(prev); prev=cur; cur=NULL; ncpu_prev=ncpu_cur;
            fprintf(out,"# CPU topology changed; new header follows\n");
            fprintf(out,"timestamp,load1,load5,load15,avg_freq_ghz,");
            fprintf(out,"MemAvailable_kb,MemUsed_kb");
            if (has_swap)
                fprintf(out,",SwapTotal_kb,SwapFree_kb,SwapUsed_kb");
            fprintf(out,",total");
            for (int i=0;i<ncpu_prev;i++) fprintf(out,",cpu%d",i);
            fprintf(out,"\n");
            continue;
        }

        /* Emit row */
        char tsbuf[40]; iso_timestamp(tsbuf,sizeof tsbuf);
        fprintf(out,"%s,%.2f,%.2f,%.2f,%.3f,", tsbuf, l1,l5,l15,avg_freq);
        fprintf(out,"%lld,%lld", mi.mem_avail_kb, mem_used_kb);
        if (has_swap)
            fprintf(out,",%lld,%lld,%lld", mi.swap_total_kb, mi.swap_free_kb, swap_used_kb);

        /* CPU % usage */
        for (int i=0;i<=ncpu_cur;i++){
            unsigned long long a1=active(&cur[i]), t1=total(&cur[i]);
            unsigned long long a0=active(&prev[i]), t0=total(&prev[i]);
            double pct=0.0; unsigned long long dt=(t1>t0)?(t1-t0):0;
            if (dt>0){
                unsigned long long da=(a1>a0)?(a1-a0):0;
                pct=(100.0*(double)da)/(double)dt;
                if (pct<0) pct=0; if (pct>100) pct=100;
            }
            fprintf(out,",%.2f", pct);
        }
        fprintf(out,"\n");

        free(prev); prev=cur; cur=NULL; ncpu_prev=ncpu_cur;
    }

    free(prev); free(cur); fclose(out); return 0;
}