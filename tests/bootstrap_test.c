// No game, driver SDK, network, injected clients or running helper needed.
#define COBJMACROS
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../settings_source.h"
#include "../proxy.c"
#include "../release_pair.h"

#define REQUIRE(x) do{if(!(x)){fprintf(stderr,"bootstrap line %d: %s, error %lu\n",__LINE__,#x,GetLastError());exit(1);}}while(0)
void (*g_dev_di8_created)(void *);
void (*g_log_tick)(void);
static int arms;
int install_bridgeprobe(HMODULE m,const wchar_t *dir,void (*log)(const char *,...)){
    (void)m;(void)dir;(void)log;
    ++arms;
    return 1;
}
static void record(const wchar_t *path,const char *s,size_t n){
    FILE *file=_wfopen(path,L"wb");
    REQUIRE(file && fwrite(s,1,n,file)==n && !fclose(file));
}
#define PUT(path,s) record(path,s,sizeof(s)-1)
static void round_trip(void){
    const int sr[]={0,1,2,4};
    unsigned tested=0;
    for(unsigned v=0;v<4*4*3*5*5*4*2*5*4*2*2;v++){
        unsigned q=v;
#define VAR(name,n) int name=q%n;q/=n
        VAR(rt,4);VAR(fg,4);VAR(motion,3);VAR(cap,5);VAR(model,5);VAR(sharp,4);
        VAR(sync,2);VAR(fps,5);VAR(tech,4);VAR(history,2);VAR(benchmark,2);
#undef VAR
        PlayerOptions old={sr[rt],fg,motion,cap,model,sharp,sync,fps,tech,history,benchmark};
        char words[192],frames[]={(char)('0'+fg),0};
        REQUIRE(valid_options(old) && format_options(old,"",words,sizeof words));
        PlayerOptions copy=parse_options(frames,words);
        REQUIRE(!memcmp(&copy,&old,sizeof copy));
        tested++;
    }
    PlayerOptions bad=recovery_options();
    char tiny[2];
    REQUIRE(!format_options(bad,NULL,tiny,sizeof tiny) && !tiny[0]);
    bad.sr=3;REQUIRE(!valid_options(bad));
    PlayerOptions typo=parse_options("39","nomotionx sharpmediumish nophistory presetkk");
    REQUIRE(!typo.fg && !typo.sr && !typo.motion && !typo.history && !typo.preset);
    printf("%u option records round tripped\n",tested);
}
static DWORD WINAPI trouble(void *arg){
    (void)arg;
    wlog("watchdog: fatal event");
    return 0;
}
static char reason[512];
static void pair_log(const char *format,...){
    va_list a;va_start(a,format);vsnprintf(reason,sizeof reason,format,a);va_end(a);
}
int wmain(int argc,wchar_t **argv){
    round_trip();
    wchar_t short_path[6],missing[MAX_PATH];
    REQUIRE(BRIDGE_PATH(short_path,L"abcde") && !wcscmp(short_path,L"abcde"));
    REQUIRE(!BRIDGE_PATH(short_path,L"abcdef") && !short_path[0]);
    REQUIRE(!BRIDGE_MODULE(NULL,short_path) && !short_path[0]);
    SettingsSource src;
    wchar_t very_long[MAX_PATH+16];wmemset(very_long,'Z',_countof(very_long)-1);
    very_long[_countof(very_long)-1]=0;
    REQUIRE(!settings_source(very_long,&src));
    REQUIRE(BRIDGE_PATH(g_dir,L"noslash"));
    REQUIRE(activate_proxy(L"arma3_x64.exe",0) && arms==0 && !log_file);
    wchar_t dir[MAX_PATH],fb[MAX_PATH],helper[MAX_PATH],settings[MAX_PATH],custom[MAX_PATH],probe[MAX_PATH],log[MAX_PATH];
    REQUIRE(BRIDGE_PATH(dir,L"build\\test-\x010d\x6587-%lu-%llu",GetCurrentProcessId(),GetTickCount64()));
    REQUIRE(BRIDGE_PATH(fb,L"%ls\\FrameBridge",dir) && BRIDGE_PATH(log,L"%ls\\arma3dlss.log",dir));
    REQUIRE(BRIDGE_PATH(custom,L"%ls\\fgbridge_on.txt",dir) && BRIDGE_PATH(probe,L"%ls\\bridgeprobe.txt",dir));
    REQUIRE(BRIDGE_PATH(helper,L"%ls\\helper64.exe",fb) && BRIDGE_PATH(settings,L"%ls\\settings.txt",fb));
    REQUIRE(BRIDGE_PATH(missing,L"%ls\\missing.exe",fb));
    REQUIRE(!settings_source(dir,&src));
    REQUIRE(CreateDirectoryW(dir,NULL) && CreateDirectoryW(fb,NULL));
    PUT(custom,"other-helper.exe\nbad-path\n3\nfakeamd motioncap\n");
    PUT(probe,"armed");
#define PASS(image,guard,count) do{REQUIRE(BRIDGE_PATH(g_dir,L"%ls\\dinput8.dll",dir)); \
    REQUIRE(activate_proxy(image,guard) && arms==count);}while(0)
    PASS(L"server.exe",0,0);REQUIRE(!log_file);
    PASS(L"arma3_x64.exe",0,0);REQUIRE(!settings_source(dir,&src));
    PUT(helper,"fixture");
    PASS(L"arma3_x64.exe",1,0);
    PASS(L"C:\\Game\\ARMA3_X64.EXE",0,1);
    REQUIRE(settings_source(dir,&src) && src.packaged && !src.read_only && src.options.sr==2 && !src.options.fg);
    REQUIRE(!wcscmp(helper,src.helper) && !wcscmp(fb,src.runtime));
    PUT(settings,"\xef\xbb\xbf" "X\r\nY\r\n1\r\ndlaa worldmotion sharpoff\tfakeamd motioncap history benchmark\r\n");
    REQUIRE(settings_source(dir,&src) && !src.read_only && !src.lines[0][0] && !src.lines[1][0]);
    REQUIRE(src.options.sr==1 && src.options.history && src.options.benchmark && !src.options.sharp &&
            src.options.fg==1 && src.options.motion==MOTION_WORLD && !wcscmp(src.helper,helper));
    PUT(settings,"");REQUIRE(settings_source(dir,&src) && src.read_only && src.options.sr==2 && !src.options.fg);
    PUT(settings,"\r\n\r\n1\r\ndlaa sharpoff worldmotion\r\n");
    REQUIRE(settings_source(dir,&src) && !src.read_only && !src.options.history && !src.options.benchmark &&
        src.options.fg==1 && src.options.sr==1 && src.options.motion==MOTION_WORLD && !src.options.sharp);
    PUT(settings,"\n\n0\n\n");REQUIRE(settings_source(dir,&src) && !src.read_only && !src.options.sr);
    PUT(settings,"\n\n2\nquality\0bad\n");REQUIRE(settings_source(dir,&src) && src.read_only && !src.options.fg);
    PUT(settings,"\n\n3\nquality\nx\n");REQUIRE(settings_source(dir,&src) && src.read_only && !src.options.fg);
    PUT(settings,"\n\n9\nquality\n");REQUIRE(settings_source(dir,&src) && src.read_only && !src.options.fg);
    char over[2048];memset(over,'x',sizeof over);record(settings,over,sizeof over);
    REQUIRE(settings_source(dir,&src) && src.read_only && !src.options.fg);
    HANDLE busy=CreateFileW(settings,GENERIC_READ,0,NULL,OPEN_EXISTING,0,NULL);
    REQUIRE(busy!=INVALID_HANDLE_VALUE && settings_source(dir,&src) && src.read_only);CloseHandle(busy);
    REQUIRE(!pair_open(missing,pair_log) && strstr(reason,"missing"));
    REQUIRE(!pair_open(helper,pair_log) && strstr(reason,"versioned"));
    if(argc>1){
        HANDLE pair=pair_open(argv[1],pair_log);
        if(!pair)fprintf(stderr,"%s\n",reason);
        REQUIRE(pair);
        HANDLE busy2=CreateFileW(argv[1],GENERIC_WRITE,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,NULL);
        REQUIRE(busy2==INVALID_HANDLE_VALUE && GetLastError()==ERROR_SHARING_VIOLATION);
        CloseHandle(pair);
        if(argc>2)REQUIRE(!pair_open(argv[2],pair_log) && strstr(reason,"versioned"));
        if(argc>3)REQUIRE(!pair_open(argv[3],pair_log) && strstr(reason,"legacy"));
        if(argc>4)REQUIRE(!pair_open(argv[4],pair_log) && strstr(reason,"protocol mismatch"));
        if(argc>5)REQUIRE(!pair_open(argv[5],pair_log) && strstr(reason,"different package revision"));
        puts("Versioned helper matched and locked, negative pair checks passed");
    }
    log_last=GetTickCount64();
    wlog("normal");REQUIRE(log_used);
    wlog("ERROR in synthetic fixture");REQUIRE(!log_used);
    AcquireSRWLockExclusive(&log_lock);
    HANDLE th=CreateThread(NULL,0,trouble,NULL,0,NULL);
    REQUIRE(th && WaitForSingleObject(th,1000)==WAIT_OBJECT_0 && emergency_state==2);
    CloseHandle(th);ReleaseSRWLockExclusive(&log_lock);log_tick();REQUIRE(!emergency_state);
    wlog("test last line");REQUIRE(log_used);log_last=GetTickCount64()-700;
    log_tick();REQUIRE(!log_used);
    IDirectInput8W *di=NULL;
    REQUIRE(SUCCEEDED(stub_DirectInput8Create(GetModuleHandleW(NULL),DIRECTINPUT_VERSION,&IID_IDirectInput8W,(void**)&di,NULL)) && di);
    IDirectInput8_Release(di);
    log_finish();
    REQUIRE(DeleteFileW(settings) && DeleteFileW(helper) && DeleteFileW(custom) && DeleteFileW(probe));
    REQUIRE(DeleteFileW(log) && RemoveDirectoryW(fb) && RemoveDirectoryW(dir));
    puts("Unicode, long, locked and invalid paths, startup gate, logging contention and DirectInput forwarding passed");
    return 0;
}
