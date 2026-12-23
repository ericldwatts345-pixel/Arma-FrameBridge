#pragma once
// Both writers enforce a common cap across sessions. Enumeration and I/O
// happen only on worker threads. Never prune a user's captures. Recognize
// this format's PID/tick names and skip reparse points at every level.
#define CAPTURE_BUDGET (12ull<<30)
#define CAPTURE_RESERVE (2ull<<30)
#define CAPTURE_PREFIX L"World24-"
static SRWLOCK capture_io=SRWLOCK_INIT;
static int capture_name(const wchar_t *s){
    size_t n=wcslen(CAPTURE_PREFIX);
    if(_wcsnicmp(s,CAPTURE_PREFIX,n))return 0;
    s+=n;
    if(!_wcsnicmp(s,L"detail-",7))s+=7;
    for(unsigned k=0;k<2;k++){
        if(*s<L'0'||*s>L'9')return 0;
        do{s++;}while(*s>=L'0' && *s<=L'9');
        if(!k && *s++!=L'-')return 0;
    }
    return !*s;
}
static int capture_size(const wchar_t *path,int level,ULONGLONG *total){
    WIN32_FIND_DATAW d;
    wchar_t glob[MAX_PATH],next[MAX_PATH];
    if(!BRIDGE_PATH(glob,L"%ls\\%ls",path,level?L"*":CAPTURE_PREFIX L"*"))return 0;
    HANDLE h=FindFirstFileW(glob,&d);
    if(h==INVALID_HANDLE_VALUE)return GetLastError()==ERROR_FILE_NOT_FOUND;
    int ok=1;
    do{
        if(d.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)continue;
        if(d.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY){
            if(level==0?!capture_name(d.cFileName):(level!=1 || _wcsicmp(d.cFileName,L"prior-mode")))continue;
            if(!BRIDGE_PATH(next,L"%ls\\%ls",path,d.cFileName) || !capture_size(next,level+1,total)){ok=0;break;}
        }else if(level){
            ULONGLONG n=((ULONGLONG)d.nFileSizeHigh<<32)|d.nFileSizeLow;
            *total=n>CAPTURE_BUDGET || *total>CAPTURE_BUDGET-n?CAPTURE_BUDGET:*total+n;
        }
    }while(FindNextFileW(h,&d));
    if(ok && GetLastError()!=ERROR_NO_MORE_FILES)ok=0;
    FindClose(h);
    return ok;
}
static int capture_room(ULONGLONG occupied,ULONGLONG available,ULONGLONG requested){
    if(occupied>CAPTURE_BUDGET || requested>CAPTURE_BUDGET-occupied)return -3;
    return available>=CAPTURE_RESERVE+requested?1:-2;
}
static int capture_create(const wchar_t *dir,ULONGLONG need){
    wchar_t base[MAX_PATH];
    if(!BRIDGE_PATH(base,L"%ls",dir))return 0;
    wchar_t *slash=wcsrchr(base,L'\\');
    if(!slash || !capture_name(slash+1))return 0;
    *slash=0;
    ULONGLONG occupied=0;
    ULARGE_INTEGER available;
    if(!GetDiskFreeSpaceExW(base,&available,NULL,NULL) || !capture_size(base,0,&occupied))return 0;
    int room=capture_room(occupied,available.QuadPart,need);
    if(room!=1)return room;
    return CreateDirectoryW(dir,NULL)?1:0;
}

// The final marker is published only after every stream is closed. A
// folder without one can be inspected, but is never a verified capture.
static int capture_complete(const wchar_t *dir,const char *kind,unsigned saved,unsigned expected,unsigned prior){
    wchar_t pending[MAX_PATH],complete[MAX_PATH];
    if(!BRIDGE_PATH(pending,L"%ls\\capture.tmp",dir) ||
       !BRIDGE_PATH(complete,L"%ls\\capture-status.txt",dir))return 0;
    FILE *f=_wfopen(pending,L"wbx");
    if(!f)return 0;
    int ok=fprintf(f,"World 24 %s\nstate=%s\nsaved=%u\nexpected=%u\nprior=%u\n",
        kind,saved==expected?"complete":"partial",saved,expected,prior)>0;
    if(fclose(f) || !ok)return 0;
    return MoveFileExW(pending,complete,MOVEFILE_WRITE_THROUGH)!=0;
}
