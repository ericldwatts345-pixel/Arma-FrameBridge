// Local package manager. Never runs in Arma, and never executes files
// from the destination or backup. A plain invocation only verifies.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <tlhelp32.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdint.h>
#include <wchar.h>
#include <io.h>
#include <fcntl.h>
#include "inventory.h"
#include "transaction.h"

static int closed(void){
    HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(snapshot==INVALID_HANDLE_VALUE)return io_error(L"Check open programs",L"Arma 3");
    PROCESSENTRY32W process={.dwSize=sizeof process};
    int ok=1;
    if(!Process32FirstW(snapshot,&process))ok=0;
    else do{
        const wchar_t *name=process.szExeFile;
        if(!_wcsicmp(name,L"arma3_x64.exe") || !_wcsicmp(name,L"arma3.exe") || !_wcsicmp(name,L"helper64.exe")){
            problem(L"Close the game and its helper before making changes",name);ok=0;break;
        }
    }while(Process32NextW(snapshot,&process));
    if(ok && GetLastError()!=ERROR_NO_MORE_FILES)ok=0;
    CloseHandle(snapshot);
    return ok;
}
static int game_directory(const wchar_t *input,Path *game){
    Path steam;
    if(!input){
        Path programs;
        if(FAILED(SHGetFolderPathW(NULL,CSIDL_PROGRAM_FILESX86,NULL,SHGFP_TYPE_CURRENT,programs.name)) ||
           !leaf(&programs,L"Steam\\steamapps\\common\\Arma 3",&steam))return 0;
        input=steam.name;
    }
    if(wcslen(input)<4 || input[1]!=L':' || (input[2]!=L'\\' && input[2]!=L'/'))return 0;
    DWORD count=GetFullPathNameW(input,MAX_PATH,game->name,NULL);
    if(count<4 || count>=MAX_PATH)return 0;
    while(count>3 && game->name[count-1]==L'\\')game->name[--count]=0;
    return count>3 && inspect(game,1)==FOUND && exists_at(game,L"arma3_x64.exe",0)==FOUND;
}
static int manage(Action action,const Path *game,const Path *pkg){
    Path store,exe,lock,limit;
    if(!leaf(game,L"WorldBackups",&store) || !leaf(game,L"arma3_x64.exe",&exe) ||
       !leaf(&store,L"manager.lock",&lock) ||
       !leaf(&store,L"W24-0000000000000000\\previous\\FrameBridge\\licenses\\Arma3UpscalingFramegen.txt",&limit) ||
       below(game,pkg) || below(pkg,game) || !_wcsicmp(game->name,pkg->name))
        return problem(L"Use a shorter library path and extract the ZIP outside the game",game->name);
    if(!closed())return 0;
    int present=inspect(&store,1);
    if(present<0 || (!present && identify(game)<0))return 0;
    if(!present && !CreateDirectoryW(store.name,NULL))return io_error(L"Create backup area",store.name);
    if(inspect(&store,1)!=FOUND || inspect(&lock,0)==ERROR_PATH)return 0;
    // Hold a read-only exclusive handle while changing files. A second
    // installer or a game launch cannot join half way through the switch.
    HANDLE gameLock=CreateFileW(exe.name,GENERIC_READ,0,NULL,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,NULL);
    if(gameLock==INVALID_HANDLE_VALUE)return io_error(L"Game executable is busy or inaccessible",exe.name);
    HANDLE owner=CreateFileW(lock.name,GENERIC_READ|GENERIC_WRITE,0,NULL,OPEN_ALWAYS,FILE_FLAG_OPEN_REPARSE_POINT,NULL);
    int ok=owner!=INVALID_HANDLE_VALUE;
    if(ok){
        ok=change(action,game,&store,pkg);
        CloseHandle(owner);
    }else io_error(L"Lock backup area",store.name);
    CloseHandle(gameLock);
    return ok;
}
int wmain(int argc,wchar_t **argv){
    if(_isatty(_fileno(stdout)))_setmode(_fileno(stdout),_O_U16TEXT);
    if(_isatty(_fileno(stderr)))_setmode(_fileno(stderr),_O_U16TEXT);
    Action action=VERIFY;
    if(argc>=2){
        if(!_wcsicmp(argv[1],L"install"))action=INSTALL;
        else if(!_wcsicmp(argv[1],L"uninstall"))action=REMOVE;
        else if(!_wcsicmp(argv[1],L"rollback"))action=ROLLBACK;
        else if(_wcsicmp(argv[1],L"verify"))goto usage;
    }
    if(argc>3 || (argc==3 && action==VERIFY))goto usage;
    Path dir,pkg;
    DWORD n=GetModuleFileNameW(NULL,dir.name,MAX_PATH);
    if(!n || n>=MAX_PATH)return 1;
    wchar_t *sep=wcsrchr(dir.name,L'\\');
    if(!sep)return 1;
    *sep=0;
    Inventory inv;
    if(!leaf(&dir,L"Payload",&pkg) || !plan(&inv,NULL,24,0) || !exact_inventory(&pkg,&inv)){
        problem(L"Package verification failed. Extract a fresh copy into an empty folder",dir.name);
        return 1;
    }
    wprintf(L"Verified all %zu World 24 payload files.\n",inv.count);
    if(action==VERIFY)return 0;
    Path game;
    if(!game_directory(argc==3?argv[2]:NULL,&game)){
        fwprintf(stderr,L"Supply the full path of the folder containing arma3_x64.exe.\n");
        goto usage;
    }
    if(!manage(action,&game,&pkg)){
        fwprintf(stderr,L"Operation did not complete. Check the messages above before launching Arma.\n");
        return 1;
    }
    return 0;
usage:
    fwprintf(stderr,L"Usage  WorldManager.exe verify | install | uninstall | rollback [\"D:\\SteamLibrary\\steamapps\\common\\Arma 3\"]\n");
    return 2;
}
