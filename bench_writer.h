#pragma once
#include "profile_shared.h"
// Latencies and GPU intervals live on different clocks. Join only by
// producer ID. No sample causes a flush or a wait on either GPU queue.
typedef struct {
    double om_cpu,mp_cpu;
    unsigned still,far_skips,repair,copies,mp_count;
} BenchTotals;
typedef struct {
    unsigned frame,id,rw,rh,ow,oh,sr,desired,motion,sharp,preset,cap;
    unsigned draws,still,far_skips,repair,copies,recording,sweep;
    double qpc_ms,elapsed_ms,handoff_ms,om_cpu,mp_cpu,vertices;
    const char *path;
    PresentCost direct;
} BenchRow;
typedef struct {
    FILE *file;
    BenchRow rows[8];
    unsigned head,size,flushed,sequence;
    int unavailable;
    LARGE_INTEGER last,freq;
    BenchTotals previous;
} BenchOutput;
static BenchOutput report;
static BenchTotals bench_totals(void){
    BenchTotals b={g_om_cpu,0,g_om_ownskip,g_om_subpx,g_rehooks,g_om_icopies,0};
    double ignored;unsigned num;
    fgb_motion_cost(&ignored,&num,&b.mp_cpu,&b.mp_count);
    return b;
}
static const char bench_fields[]=
    "schema,frame,producer,path,qpc_ms,frame_ms,stall,handoff_ms,sr_ack_ms,sr_submit_ms,reflex_ms,"
    "display_thread_ms,present_ms,gpu_interval_ms,gpu_hud_ms,gpu_motion_ms,gpu_sr_ms,"
    "output_w,output_h,render_w,render_h,sr_requested,sr_backend,sr_applied,fg_backend,"
    "desired_x,requested_x,accepted_x,count_source,count,reset,game_reset,scene,suspension,"
    "motion,sharp,preset,cap,limit_us,vsync_off,history,sweep,draws,still,far_skips,so_vertices,"
    "object_cpu_ms,motion_cpu_ms,rehooks,record_copies\n";
static void write_duration(FILE *file,double ms){
    if(ms>=0 && isfinite(ms))fprintf(file,",%.5f",ms);else fputc(',',file);
}
static void bench_emit(void){
    BenchRow r=report.rows[report.head];
    report.head=(report.head+1)%_countof(report.rows);report.size--;
    Sample s=empty_sample(r.id);
    int submitted=r.id!=UINT32_MAX && fgb_sample(r.id,&s);
    FILE *f=report.file;
    FrameReceipt h=s.receipt;
    PresentCost d=h.display;
    if(r.id==UINT32_MAX)d=r.direct;
    const char *counts[]={"missing","dxgi","nvidia","amd_estimate","occluded","failed"};
    const char *pauses[]={"none","no_scene","overlay","sr_failure"};
    const char *modes[]={"full","fast","world","inactive"};
    const char *backends[]={"none","nvidia","amd"};
    fprintf(f,"2,%u,",r.frame);
    if(r.id!=UINT32_MAX)fprintf(f,"%u",r.id);
    fprintf(f,",%s,%.5f,%.5f,%u,%.5f",r.path,r.qpc_ms,r.elapsed_ms,(unsigned)(r.elapsed_ms>=1000),r.handoff_ms);
    write_duration(f,s.ack_ms);write_duration(f,h.dispatch_ms);write_duration(f,h.pacing_ms);
    write_duration(f,h.display_cpu_ms);write_duration(f,d.present_ms);
    write_duration(f,s.frame_gpu_ms);write_duration(f,s.hud_gpu_ms);
    write_duration(f,s.motion_gpu_ms);write_duration(f,s.sr_gpu_ms);
    fprintf(f,",%u,%u,%u,%u,%s,",r.ow,r.oh,r.rw,r.rh,SR_KEYS[r.sr]);
    int has=d.kind && d.kind<_countof(counts);
    if(r.id==UINT32_MAX)fputs("none,0,none",f);
    else if(has)fprintf(f,"%s,%u,%s",backends[h.sr_backend<3?h.sr_backend:0],h.sr_applied,
                   backends[h.fg_backend<3?h.fg_backend:0]);
    else fputs("unknown,,unknown",f);
    fprintf(f,",%u,",r.desired+1);
    if(submitted)fprintf(f,"%u",s.requested+1);
    fputc(',',f);
    if(has && d.kind!=COUNT_FAILED)fprintf(f,"%u",d.extra+1);
    fprintf(f,",%s,",has?counts[d.kind]:"missing");
    if(has)fprintf(f,"%u,%u",d.count,d.reset);else fputc(',',f);
    if(submitted)fprintf(f,",%u,%u",s.game_reset,s.scene);else fputs(",,",f);
    fprintf(f,",%s,%s,%s,%s,%s,",has && h.suspended<4?pauses[h.suspended]:"unknown",modes[r.motion],
            SHARP_KEYS[r.sharp],PRESET_KEYS[r.preset],CAP_KEYS[r.cap]);
    if(submitted)fprintf(f,"%u,%u",s.limit_us,s.vsync_off);else fputc(',',f);
    fprintf(f,",%u,%u,%u,%u,%u,%.0f,%.5f",r.recording,r.sweep,r.draws,r.still,r.far_skips,r.vertices,r.om_cpu);
    write_duration(f,r.mp_cpu);
    fprintf(f,",%u,%u\n",r.repair,r.copies);
    if(!(++report.flushed%30))fflush(f);
}
static void bench_close(void){
    if(!report.file)return;
    int failed=ferror(report.file);
    while(report.size && !failed){bench_emit();failed=ferror(report.file);}
    if(fclose(report.file))failed=1;
    report.file=NULL;report.size=report.head=0;
    g_om_timing=g_sweep_i>=0;
    if(failed){report.unavailable=1;g_log("benchmark write failed, closed");}
    else g_log("benchmark closed after %u rows",report.flushed);
}
static void bench_row(void){
    if(report.file && ferror(report.file)){bench_close();return;}
    if(report.unavailable || (g_frame&31) || g_live_state==2)return;
    int want=benchmark_requested;
    wchar_t path[MAX_PATH];
#ifdef FGB_DEV
    if(BRIDGE_PATH(path,L"%ls\\bench_go.txt",g_dir))want|=GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES;
#endif
    if(!want){bench_close();return;}
    if(report.file || g_live_state!=1)return;
    SYSTEMTIME t;GetLocalTime(&t);
    if(!BRIDGE_PATH(path,L"%ls\\bench",g_dir) ||
       (!CreateDirectoryW(path,NULL) && GetLastError()!=ERROR_ALREADY_EXISTS) ||
       !BRIDGE_PATH(path,L"%ls\\bench\\bench_%04u%02u%02u_%02u%02u%02u_%lu_%u.csv",g_dir,
             t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,GetCurrentProcessId(),++report.sequence) ||
       !(report.file=_wfopen(path,L"wbx"))){
        report.unavailable=1;g_log("benchmark unavailable, check folder length and permissions");return;
    }
    report.head=report.size=report.flushed=0;
    setvbuf(report.file,NULL,_IOFBF,1<<16);
    fputs(bench_fields,report.file);fflush(report.file);
    g_om_timing=1;
    QueryPerformanceFrequency(&report.freq);QueryPerformanceCounter(&report.last);
    report.previous=bench_totals();g_log("benchmark v2 on: %ls",path);
}
static unsigned counter_diff(unsigned current,unsigned old){return current>=old?current-old:current;}
static void bench_take(unsigned producer,const char *path,double handoff_ms){
    if(!report.file)return;
    LARGE_INTEGER now;QueryPerformanceCounter(&now);
    BenchTotals t=bench_totals(),b=report.previous;
    if(report.size==_countof(report.rows))bench_emit();
    BenchRow *r=&report.rows[(report.head+report.size++)%_countof(report.rows)];
    unsigned motion=producer==UINT32_MAX || !reconstruct?3:motion_fallback?MOTION_FAST:g_motion_mode;
    double scale=1000.0/report.freq.QuadPart;
    *r=(BenchRow){
        g_frame,producer,g_rw,g_rh,g_live_w,g_live_h,(unsigned)g_sr_mode,desired_fg,motion,
        g_sharp,g_preset,g_fcap,(unsigned)g_om_nseg,counter_diff(t.still,b.still),counter_diff(t.far_skips,b.far_skips),
        counter_diff(t.repair,b.repair),counter_diff(t.copies,b.copies),
        record_enabled && !hist.disabled && hist.saves<HIST_LIMIT && !hist.job,(unsigned)(g_sweep_i+1),
        now.QuadPart*scale,(now.QuadPart-report.last.QuadPart)*scale,handoff_ms,
        t.om_cpu>=b.om_cpu?t.om_cpu-b.om_cpu:0,
        t.mp_count>b.mp_count && t.mp_cpu>=b.mp_cpu?t.mp_cpu-b.mp_cpu:-1,
        fmax(0,g_om_used/16.0*2-poseBypassed),path,{0}
    };
    report.previous=t;report.last=now;
}
static void bench_direct(HRESULT hr,LARGE_INTEGER start,LARGE_INTEGER end){
    if(!report.file)return;
    bench_take(UINT32_MAX,"transition",0);
    BenchRow *r=&report.rows[(report.head+report.size-1)%_countof(report.rows)];
    r->direct=(PresentCost){
        hr==S_OK?COUNT_DXGI:FAILED(hr)?COUNT_FAILED:COUNT_HIDDEN,hr==S_OK,0,1,
        (end.QuadPart-start.QuadPart)*1000.0/report.freq.QuadPart
    };
    r->recording=0;
    r->draws=0;r->vertices=0;
}
