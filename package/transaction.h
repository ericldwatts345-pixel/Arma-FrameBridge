#pragma once
// All moves are on one volume, between named components of this game and
// its own transaction. No replace flag, recursive deletion or file pruning.
static const wchar_t pending[]=L"pending.dat",complete[]=L"complete.dat";
typedef struct {Path root,old,stage; int from,to;} Change;
typedef enum {VERIFY,INSTALL,REMOVE,ROLLBACK} Action;

static int read_change(const Path *dir,const wchar_t *name,Change *tx){
    Path p;
    if(!leaf(dir,name,&p) || inspect(&p,0)!=FOUND)return 0;
    HANDLE h=CreateFileW(p.name,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,NULL);
    if(h==INVALID_HANDLE_VALUE)return io_error(L"Read transaction",p.name);
    BYTE b[7];DWORD n;
    int ok=ReadFile(h,b,sizeof b,&n,NULL) && n==6 && !memcmp(b,"W24T",4);
    CloseHandle(h);
    if(!ok || !(b[4]==0 || b[4]==23 || b[4]==24) || !(b[5]==0 || b[5]==23 || b[5]==24))
        return problem(L"Invalid transaction",p.name);
    tx->root=*dir;tx->from=b[4];tx->to=b[5];
    return leaf(dir,L"previous",&tx->old) && inspect(&tx->old,1)==FOUND &&
        leaf(dir,L"stage",&tx->stage) && inspect(&tx->stage,1)==FOUND;
}
static int rename_record(const Change *tx,const wchar_t *before,const wchar_t *after){
    Path a,b;
    if(!leaf(&tx->root,before,&a) || !leaf(&tx->root,after,&b) || inspect(&a,0)!=FOUND)return 0;
    return MoveFileExW(a.name,b.name,MOVEFILE_WRITE_THROUGH) || io_error(L"Commit transaction",b.name);
}
static int prepare_record(const Change *tx){
    Path p;
    if(!leaf(&tx->root,L"plan.tmp",&p))return 0;
    HANDLE h=CreateFileW(p.name,GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);
    if(h==INVALID_HANDLE_VALUE)return io_error(L"Prepare transaction",p.name);
    BYTE b[]={'W','2','4','T',(BYTE)tx->from,(BYTE)tx->to};DWORD n;
    int ok=WriteFile(h,b,sizeof b,&n,NULL) && n==sizeof b && FlushFileBuffers(h);
    if(!CloseHandle(h) || !ok)return problem(L"Cannot save transaction",p.name);
    return rename_record(tx,L"plan.tmp",pending);
}
static int component(const Path *src,const Path *dst,int runtime){
    const wchar_t *name=runtime?folder:proxy;
    Path a,b;
    if(inspect(src,1)!=FOUND || inspect(dst,1)!=FOUND ||
       !leaf(src,name,&a) || !leaf(dst,name,&b) || !below(src,&a) || !below(dst,&b) ||
       inspect(&a,runtime)!=FOUND || inspect(&b,runtime)!=ABSENT)return problem(L"Move conflict",name);
    return MoveFileExW(a.name,b.name,MOVEFILE_WRITE_THROUGH) || io_error(L"Move component",a.name);
}

// Invert the activation sequence. Preflight both components before moving
// either. An unexpected edit after a crash is never taken for our own file.
static int undo(const Path *game,const Change *tx){
    int saved[2],active[2];
    for(int i=0;i<2;i++){
        const wchar_t *name=i?folder:proxy;
        int live=exists_at(game,name,i),held=exists_at(&tx->old,name,i),stage=exists_at(&tx->stage,name,i);
        if(live<0 || held<0 || stage<0)return 0;
        if(tx->from){
            if(!matches(held?&tx->old:game,pair_names[i],pair_hash(tx->from,i)))return 0;
        }else if(held)return problem(L"Unexpected backup component",name);
        saved[i]=held;
        active[i]=live && (!tx->from || held);
        if(active[i] && (!tx->to || stage || !matches(game,pair_names[i],pair_hash(tx->to,i))))return 0;
    }
    for(int i=0;i<2;i++)if(active[i] && !component(game,&tx->stage,i))return 0;
    for(int i=1;i>=0;i--)if(saved[i] && !component(&tx->old,game,i))return 0;
    if(identify(game)!=tx->from || !rename_record(tx,pending,L"restored.dat"))return 0;
    wprintf(L"Verified recovery of previous state (%d). Data retained in %ls\n",tx->from,tx->root.name);
    return 1;
}

static int activate(const Path *game,const Change *tx,const Inventory *inv,int upgrade){
    if(tx->from && (!component(game,&tx->old,0) || !component(game,&tx->old,1) ||
                   identify(&tx->old)!=tx->from))return 0;
    if(upgrade && tx->from){
        // A settings edit during staging must not silently lose the race.
        if(*inv->config_hash){
            if(!matches(&tx->old,settings,inv->config_hash))return 0;
        }else if(exists_at(&tx->old,settings,0)!=ABSENT)return 0;
    }
    if(tx->to && (!component(&tx->stage,game,1) || !component(&tx->stage,game,0) ||
                 !verify_files(game,inv)))return 0;
    return identify(game)==tx->to && rename_record(tx,pending,complete);
}

static int txn_name(const wchar_t *id){
    return wcslen(id)==20 && !wcsncmp(id,L"W24-",4) && wcsspn(id+4,L"0123456789ABCDEF")==16;
}
static int transactions(const Path *store,Path *newest,Path *unfinished,unsigned long long *last){
    WIN32_FIND_DATAW fd;Path glob;
    newest->name[0]=unfinished->name[0]=0;
    *last=0;
    if(wcslen(store->name)+7>MAX_PATH)return 0;
    swprintf(glob.name,MAX_PATH,L"%ls\\W24-*",store->name);
    HANDLE scan=FindFirstFileW(glob.name,&fd);
    if(scan==INVALID_HANDLE_VALUE)return GetLastError()==ERROR_FILE_NOT_FOUND || io_error(L"List backups",store->name);
    int ok=1;
    do{
        const wchar_t *name=fd.cFileName;
        if(!txn_name(name))continue;
        Path dir;
        if(!leaf(store,name,&dir) || inspect(&dir,1)!=FOUND){ok=0;break;}
        unsigned long long id=wcstoull(name+4,NULL,16);
        if(*last<id)*last=id;
        int opened=exists_at(&dir,pending,0),done=exists_at(&dir,complete,0);
        if(opened<0 || done<0 || (opened && (done || *unfinished->name))){ok=0;break;}
        if(opened)*unfinished=dir;
        if(done && wcscmp(dir.name,newest->name)>0)*newest=dir;
    }while(FindNextFileW(scan,&fd));
    if(ok && GetLastError()!=ERROR_NO_MORE_FILES)ok=0;
    FindClose(scan);
    return ok || problem(L"Ambiguous or unreadable backup records",store->name);
}
static int change(Action action,const Path *game,const Path *store,const Path *pkg){
    Path recent,unfinished;
    unsigned long long last;
    if(!transactions(store,&recent,&unfinished,&last))return 0;
    if(*unfinished.name){
        if(action!=ROLLBACK)return problem(L"Interrupted transaction. Use Rollback before continuing",unfinished.name);
        Change tx;
        return read_change(&unfinished,pending,&tx) && undo(game,&tx);
    }
    Change tx={0},prior;
    tx.from=identify(game);
    if(tx.from<0)return 0;
    const Path *source=game;
    if(action==REMOVE){
        if(!tx.from){wprintf(L"No active installation.\n");return 1;}
        if(tx.from!=24)return problem(L"This manager removes only this World 24 build",game->name);
    }else if(action==ROLLBACK){
        if(!*recent.name)return problem(L"No previous transaction",store->name);
        if(!read_change(&recent,complete,&prior) || prior.to!=tx.from || identify(&prior.old)!=prior.from)
            return problem(L"Incomplete or unrelated backup",recent.name);
        source=&prior.old;
        tx.to=prior.from;
    }else tx.to=24;

    Inventory inv;
    if(tx.to && !plan(&inv,source,tx.to,action==ROLLBACK))return 0;
    FILETIME now;GetSystemTimeAsFileTime(&now);
    unsigned long long tick=((unsigned long long)now.dwHighDateTime<<32)|now.dwLowDateTime;
    if(last==UINT64_MAX)return problem(L"Backup index exhausted",store->name);
    if(tick<=last)tick=last+1;
    wchar_t id[32];
    swprintf(id,_countof(id),L"W24-%016llX",tick);
    if(!txn_name(id) || !new_folder(store,id,&tx.root) || !new_folder(&tx.root,L"previous",&tx.old) ||
        !new_folder(&tx.root,L"stage",&tx.stage))return 0;
    if(tx.to && !stage_files(&tx.stage,pkg,source,&inv))return 0;
    if(identify(game)!=tx.from || !prepare_record(&tx))return 0;
    if(!activate(game,&tx,&inv,action==INSTALL)){
        if(!undo(game,&tx))problem(L"Recovery pending. Keep Arma closed and use Rollback",tx.root.name);
        return 0;
    }
    if(tx.to)wprintf(L"Verified World %d in %ls\n",tx.to,game->name);
    else wprintf(L"Verified removal. No active FrameBridge or proxy in %ls\n",game->name);
    wprintf(L"Transaction %ls. Previous files and extras retained in %ls\n",id,tx.old.name);
    return 1;
}
