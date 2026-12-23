#pragma once
// Hashes are compiled into the package manager, never taken from the
// directory being upgraded. Only names in this table can be installed.
typedef struct {const wchar_t *name; const char *hash;} Pin;
#include "package_pins.h"

enum { ABSENT=0, FOUND=1, ERROR_PATH=-1, COMPONENTS=23 };
_Static_assert(_countof(current)==COMPONENTS && _countof(previous)==2, "change the file policy with the manifest");
static const wchar_t proxy[]=L"dinput8.dll",folder[]=L"FrameBridge";
static const wchar_t helper[]=L"FrameBridge\\helper64.exe",settings[]=L"FrameBridge\\settings.txt";
static const wchar_t notices[]=L"FrameBridge\\licenses";
static const wchar_t *const pair_names[]={proxy,helper};
typedef struct { wchar_t name[MAX_PATH]; } Path;

static int problem(const wchar_t *reason,const wchar_t *item){
    fwprintf(stderr,L"%ls -- %ls\n",reason,item);
    return 0;
}
static int io_error(const wchar_t *operation,const wchar_t *item){
    DWORD code=GetLastError();
    fwprintf(stderr,L"%ls failed (%lu) -- %ls\n",operation,code,item);
    return 0;
}
static int leaf(const Path *base,const wchar_t *name,Path *out){
    // All relative names are compiled in, generated locally or validated
    // backup IDs. Never concatenate an untrusted name from a directory.
    size_t n=wcslen(base->name);
    if(!n || !*name || *name==L'\\' || wcspbrk(name,L":/?*\"<>|") || wcsstr(name,L"..") ||
       n+wcslen(name)+2>_countof(out->name))return problem(L"Unsafe or overlong path",name);
    memcpy(out->name,base->name,n*sizeof(wchar_t));
    out->name[n]=L'\\';
    wcscpy(out->name+n+1,name);
    return 1;
}
static int below(const Path *root,const Path *path){
    size_t n=wcslen(root->name);
    return n && !_wcsnicmp(root->name,path->name,n) && path->name[n]==L'\\';
}
static int inspect(const Path *p,int directory){
    DWORD a=GetFileAttributesW(p->name);
    if(a==INVALID_FILE_ATTRIBUTES){
        DWORD e=GetLastError();
        if(e==ERROR_FILE_NOT_FOUND || e==ERROR_PATH_NOT_FOUND)return ABSENT;
        io_error(L"Read attributes",p->name);return ERROR_PATH;
    }
    if((a&FILE_ATTRIBUTE_REPARSE_POINT) || !!(a&FILE_ATTRIBUTE_DIRECTORY)!=!!directory){
        problem(L"Unexpected link or file type",p->name);return ERROR_PATH;
    }
    return FOUND;
}
static int exists_at(const Path *base,const wchar_t *name,int directory){
    Path p;return leaf(base,name,&p)?inspect(&p,directory):ERROR_PATH;
}
static int new_folder(const Path *base,const wchar_t *name,Path *out){
    if(!leaf(base,name,out))return 0;
    if(!CreateDirectoryW(out->name,NULL))return io_error(L"Create folder",out->name);
    return inspect(out,1)==FOUND;
}
static int fingerprint(const Path *p,char hex[65]){
    BYTE buffer[65536],bytes[32];DWORD n;
    BCRYPT_ALG_HANDLE alg=NULL;
    BCRYPT_HASH_HANDLE hash=NULL;
    int ok=0;
    if(inspect(p,0)!=FOUND)return 0;
    HANDLE file=CreateFileW(p->name,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN|FILE_FLAG_OPEN_REPARSE_POINT,NULL);
    if(file==INVALID_HANDLE_VALUE)return io_error(L"Read file",p->name);
    BY_HANDLE_FILE_INFORMATION info;
    if(!GetFileInformationByHandle(file,&info) || (info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) ||
       BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,NULL,0)<0 ||
       BCryptCreateHash(alg,&hash,NULL,0,NULL,0,0)<0)goto done;
    for(;;){
        if(!ReadFile(file,buffer,sizeof buffer,&n,NULL))goto done;
        if(!n)break;
        if(BCryptHashData(hash,buffer,n,0)<0)goto done;
    }
    if(BCryptFinishHash(hash,bytes,sizeof bytes,0)<0)goto done;
    for(int i=0;i<32;i++)snprintf(hex+2*i,3,"%02x",bytes[i]);
    ok=1;
done:
    if(hash)BCryptDestroyHash(hash);
    if(alg)BCryptCloseAlgorithmProvider(alg,0);
    CloseHandle(file);
    return ok || problem(L"Cannot compute file digest",p->name);
}
static const char *lookup(const Pin *pins,size_t count,const wchar_t *name){
    for(size_t i=0;i<count;i++)if(!wcscmp(name,pins[i].name))return pins[i].hash;
    return NULL;
}
static const char *pair_hash(unsigned world,int index){
    if(world==24)return lookup(current,_countof(current),pair_names[index]);
    if(world==23)return lookup(previous,_countof(previous),pair_names[index]);
    return NULL;
}
static int matches(const Path *root,const wchar_t *name,const char *expected){
    Path p;char got[65];
    return (expected && leaf(root,name,&p) && fingerprint(&p,got) && !strcmp(got,expected)) ||
        problem(L"Missing or changed file",name);
}
static int identify(const Path *root){
    int dll=exists_at(root,proxy,0),runtime=exists_at(root,folder,1);
    if(dll==ABSENT && runtime==ABSENT)return 0;
    if(dll==FOUND && runtime==FOUND){
        Path p;char a[65],b[65];
        if(leaf(root,proxy,&p) && fingerprint(&p,a) && leaf(root,helper,&p) && fingerprint(&p,b)){
            for(int i=24;i>=23;i--){
                const char *x=pair_hash(i,0),*y=pair_hash(i,1);
                if(x && y && !strcmp(x,a) && !strcmp(y,b))return i;
            }
        }
    }
    problem(L"Unrecognized or incomplete pair. Preserve both items and inspect manually",root->name);
    return -1;
}
typedef struct {
    Pin files[COMPONENTS];
    char config_hash[65];
    size_t count;
    unsigned world;
} Inventory;

// On upgrade keep the user's exact settings. Rollback reconstitutes only
// pinned runtime components and the saved settings. Neither path imports
// source.txt, an old uninstall script, or an unlisted library.
static int plan(Inventory *inv,const Path *settings_root,unsigned world,int rollback){
    *inv=(Inventory){.world=world};
    for(unsigned i=0;i<COMPONENTS;i++){
        Pin item=current[i];
        const wchar_t *name=item.name;
        if(world==23){
            const char *old=lookup(previous,_countof(previous),name);
            if(old)item.hash=old;
            else if(!wcscmp(name,L"FrameBridge\\version.txt") ||
                    !wcscmp(name,L"FrameBridge\\build.json") ||
                    !wcscmp(name,L"FrameBridge\\README.txt"))continue;
        }
        if(settings_root && !wcscmp(name,settings)){
            Path file;
            if(!leaf(settings_root,settings,&file))return 0;
            int status=inspect(&file,0);
            if(status==ERROR_PATH)return 0;
            if(status==FOUND){
                if(!fingerprint(&file,inv->config_hash))return 0;
                item.hash=inv->config_hash;
            }else if(rollback)continue;
        }
        inv->files[inv->count++]=item;
    }
    return 1;
}
static int verify_files(const Path *root,const Inventory *inv){
    for(size_t i=0;i<inv->count;i++)
        if(!matches(root,inv->files[i].name,inv->files[i].hash))return 0;
    return identify(root)==(int)inv->world;
}
static int exact_inventory(const Path *root,const Inventory *inv){
    const wchar_t *sub[]={L"",folder,notices};
    size_t files=0;
    for(unsigned i=0;i<_countof(sub);i++){
        Path dir=*root,glob;
        if(i && !leaf(root,sub[i],&dir))return 0;
        if(inspect(&dir,1)!=FOUND || wcslen(dir.name)+3>MAX_PATH)return problem(L"Missing or overlong folder",dir.name);
        swprintf(glob.name,MAX_PATH,L"%ls\\*",dir.name);
        WIN32_FIND_DATAW fd;
        HANDLE scan=FindFirstFileW(glob.name,&fd);
        if(scan==INVALID_HANDLE_VALUE)return io_error(L"List directory",dir.name);
        int ok=1;
        do{
            const wchar_t *entry=fd.cFileName;
            if(!wcscmp(entry,L".") || !wcscmp(entry,L".."))continue;
            if(fd.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT){ok=0;break;}
            if(fd.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY){
                if((!i && !wcscmp(entry,folder)) || (i==1 && !wcscmp(entry,L"licenses")))continue;
                ok=0;break;
            }
            wchar_t name[MAX_PATH];
            int n=swprintf(name,_countof(name),L"%ls%ls%ls",sub[i],i?L"\\":L"",entry);
            if(n<=0 || n>=MAX_PATH || !lookup(inv->files,inv->count,name)){ok=0;break;}
            files++;
        }while(FindNextFileW(scan,&fd));
        if(ok && GetLastError()!=ERROR_NO_MORE_FILES)ok=0;
        FindClose(scan);
        if(!ok)return problem(L"Unexpected files or enumeration failed",dir.name);
    }
    if(files!=inv->count)return problem(L"Missing file from inventory",root->name);
    return verify_files(root,inv);
}
static int stage_files(const Path *stage,const Path *pkg,const Path *from,const Inventory *inv){
    Path fb,licenses;
    if(!new_folder(stage,folder,&fb) || !new_folder(&fb,L"licenses",&licenses))return 0;
    for(size_t i=0;i<inv->count;i++){
        const wchar_t *name=inv->files[i].name;
        int saved=(!wcscmp(name,settings) && *inv->config_hash) ||
            (inv->world==23 && (!wcscmp(name,proxy) || !wcscmp(name,helper)));
        Path a,b;
        if(!leaf(saved?from:pkg,name,&a) || !leaf(stage,name,&b) || inspect(&a,0)!=FOUND)return 0;
        if(!CopyFileW(a.name,b.name,TRUE))return io_error(L"Stage file",b.name);
    }
    if(*inv->config_hash)wprintf(L"Preserving settings.txt byte for byte.\n");
    return exact_inventory(stage,inv);
}
