#pragma once
// One append handle, an explicit size limit per record and a small batch
// for routine diagnostics. No background thread and no unload-time wait.
static SRWLOCK log_lock=SRWLOCK_INIT;
static HANDLE log_file;
static char log_batch[8192];
static DWORD log_used;
static ULONGLONG log_last;
static DWORD log_start_bytes;
static char log_start[512];
// A watchdog cannot wait for an I/O lock held by the render thread.
// Its one fatal diagnostic has a private mailbox consumed on the next tick.
static volatile LONG emergency_state;
static char emergency_record[4096];
static DWORD emergency_bytes;
static int log_error(const char *text){
    char lower[4096];
    unsigned i=0;
    for(;text[i] && i<sizeof lower-1;i++){
        char c=text[i];
        lower[i]=c>='A' && c<='Z'?c+('a'-'A'):c;
    }
    lower[i]=0;
    const char *keys[]={"error","fail","lost","unavailable","fallback","watchdog",
       "timeout","missing","stopping","saved","incompatible","mismatch","denied","cannot"};
    for(i=0;i<_countof(keys);++i)if(strstr(lower,keys[i]))return 1;
    return 0;
}
static void flush_locked(void){
    if(!log_used || !log_file || log_file==INVALID_HANDLE_VALUE)return;
    DWORD count=0;
    if(!WriteFile(log_file,log_batch,log_used,&count,NULL) || count!=log_used){
        CloseHandle(log_file);log_file=INVALID_HANDLE_VALUE;
    }
    log_last=GetTickCount64();log_used=0;
}
static void drain_locked(void){
    if(InterlockedCompareExchange(&emergency_state,2,2)!=2)return;
    if(log_used+emergency_bytes>sizeof log_batch)flush_locked();
    if(log_file && log_file!=INVALID_HANDLE_VALUE){
        memcpy(log_batch+log_used,emergency_record,emergency_bytes);
        log_used+=emergency_bytes;
        flush_locked();
    }
    InterlockedExchange(&emergency_state,0);
}
static void log_tick(void){
    if(!TryAcquireSRWLockExclusive(&log_lock))return;
    drain_locked();
    if(log_used && GetTickCount64()-log_last>=500)flush_locked();
    ReleaseSRWLockExclusive(&log_lock);
}
static void log_flush(void){
    AcquireSRWLockExclusive(&log_lock);
    drain_locked();flush_locked();
    ReleaseSRWLockExclusive(&log_lock);
}
static void log_finish(void){
    if(!TryAcquireSRWLockExclusive(&log_lock))return;
    drain_locked();flush_locked();
    if(log_file && log_file!=INVALID_HANDLE_VALUE)CloseHandle(log_file);
    log_file=INVALID_HANDLE_VALUE;
    ReleaseSRWLockExclusive(&log_lock);
}
static HANDLE open_log(void){
    return CreateFileW(g_log_path,FILE_APPEND_DATA|FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        NULL,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
}
static void log_maintain(void){
    // File rotation is deferred until the real input DLL is requested,
    // outside loader attachment. Never overwrite a previous log.
    AcquireSRWLockExclusive(&log_lock);
    LARGE_INTEGER size;
    if(log_file && log_file!=INVALID_HANDLE_VALUE && GetFileSizeEx(log_file,&size) && size.QuadPart>(4ll<<20)){
        wchar_t old[MAX_PATH];
        if(BRIDGE_PATH(old,L"%ls.%lu.%llu.bak",g_log_path,GetCurrentProcessId(),GetTickCount64())){
            flush_locked();
            if(log_file!=INVALID_HANDLE_VALUE){
                CloseHandle(log_file);
                int moved=MoveFileW(g_log_path,old);
                log_file=open_log();
                if(moved && log_file!=INVALID_HANDLE_VALUE && log_start_bytes){
                    memcpy(log_batch,log_start,log_start_bytes);log_used=log_start_bytes;
                    flush_locked();
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&log_lock);
}
static void wlog(const char *fmt,...){
    SYSTEMTIME t;GetLocalTime(&t);
    char row[4096];
    int start=snprintf(row,sizeof row,"[%02u:%02u:%02u.%03u] ",t.wHour,t.wMinute,t.wSecond,t.wMilliseconds);
    va_list args;va_start(args,fmt);
    int n=vsnprintf(row+start,sizeof row-start-2,fmt,args);va_end(args);
    if(n<0)strcpy(row+start,"unprintable diagnostic");
    size_t length=strlen(row);
    int urgent=log_error(row+start);
    row[length++]='\r';row[length++]='\n';row[length]=0;
    if(strstr(fmt,"watchdog")){
        if(!TryAcquireSRWLockExclusive(&log_lock)){
            if(InterlockedCompareExchange(&emergency_state,1,0)==0){
                memcpy(emergency_record,row,length);emergency_bytes=(DWORD)length;
                InterlockedExchange(&emergency_state,2);
            }else OutputDebugStringA(row);
            return;
        }
    }else AcquireSRWLockExclusive(&log_lock);
    if(!log_start_bytes && length<sizeof log_start){
        memcpy(log_start,row,length);log_start_bytes=(DWORD)length;
    }
    drain_locked();
    if(!log_file)log_file=open_log();
    if(log_used+length>sizeof log_batch)flush_locked();
    if(log_file!=INVALID_HANDLE_VALUE){
        memcpy(log_batch+log_used,row,length);log_used+=(DWORD)length;
        if(!log_last || urgent || GetTickCount64()-log_last>=500)flush_locked();
    }
    ReleaseSRWLockExclusive(&log_lock);
}
