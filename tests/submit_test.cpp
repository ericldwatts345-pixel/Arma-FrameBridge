#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <dxgi.h>
struct ID3D12CommandList {};
#include "../helper/submit.h"

static int fail,issued,stage;
static HRESULT next(){ return ++stage==fail?E_FAIL:S_OK; }
struct Alloc { HRESULT Reset(){return next();} };
struct List : ID3D12CommandList {
    HRESULT Reset(Alloc*,void*){return next();}
    HRESULT Close(){return next();}
};
struct Fence{};
struct Queue{
    HRESULT Wait(Fence*,uint64_t){return next();}
    void ExecuteCommandLists(unsigned,ID3D12CommandList**){++issued;}
    HRESULT Signal(Fence*,uint64_t){return next();}
};
#define CHECK(x) do{if(!(x)){fprintf(stderr,"submission line %d, step %d\n",__LINE__,fail);return 1;}}while(0)
int main(){
    auto check=[](HRESULT hr,const char*){return SUCCEEDED(hr);};
    for(int previous=0;previous<2;previous++){
        int ops=5+previous;
        for(fail=0;fail<=ops;fail++){
            Queue q;List list;Alloc a;Fence f;
            stage=issued=0;
            uint64_t lease=22;
            bool ok=start_list(&a,&list,check) &&
                 submit_list(&q,&list,&f,70,previous?&f:nullptr,23,&f,24,lease,check);
            CHECK(ok==(fail==0));
            CHECK(issued==(fail==0 || fail==ops));
            CHECK(stage==(fail?fail:ops));
            CHECK(lease==(fail?22:24));
        }
    }
    CHECK(display_result(DXGI_STATUS_OCCLUDED)==DisplayResult::Hidden);
    CHECK(display_result(DXGI_ERROR_DEVICE_REMOVED)==DisplayResult::Failed);
    CHECK(display_result(S_OK)==DisplayResult::Shown);
    puts("D3D12 submission and display failure tests passed");
}
