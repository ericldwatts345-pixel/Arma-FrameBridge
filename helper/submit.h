#pragma once
// Queue operations have independent failure domains. Only a successful
// signal establishes the new allocator lease. Present cannot undo it.
template<class Alloc,class List,class Check>
static bool start_list(Alloc *allocator,List *commands,Check check){
    return check(allocator->Reset(),"allocator reset") &&
           check(commands->Reset(allocator,nullptr),"command list reset");
}
template<class Queue,class List,class Fence,class Check>
static bool submit_list(Queue *q,List *list,Fence *input,uint64_t ready,Fence *previous,uint64_t prev,
                        Fence *retire,uint64_t value,uint64_t &lease,Check check){
    if(!check(list->Close(),"close") || !check(q->Wait(input,ready),"wait for producer"))return false;
    if(previous && !check(q->Wait(previous,prev),"wait for preceding reader"))return false;
    ID3D12CommandList *lists[]={list};
    q->ExecuteCommandLists(1,lists);
    if(!check(q->Signal(retire,value),"retirement signal"))return false;
    lease=value;
    return true;
}
enum class DisplayResult { Shown, Hidden, Failed };
static DisplayResult display_result(HRESULT hr){
    if(FAILED(hr))return DisplayResult::Failed;
    return hr==S_OK?DisplayResult::Shown:DisplayResult::Hidden;
}
