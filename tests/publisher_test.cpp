#include "../helper/publisher.h"
#include <stdio.h>
int wmain(int argc,wchar_t **argv){
    if(argc!=3)return 1;
    Publisher v=!wcscmp(argv[1],L"AMD")?Publisher::AMD:Publisher::Nvidia;
    bool valid=wcscmp(argv[1],L"neither")!=0;
    if(pin_library(argv[2],v)!=valid ||
       pin_library(argv[2],v==Publisher::AMD?Publisher::Nvidia:Publisher::AMD))return 2;
    wprintf(L"%ls policy passed: %ls\n",argv[1],argv[2]);
    return 0;
}
