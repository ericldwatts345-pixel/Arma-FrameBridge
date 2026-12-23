#pragma once
#include <windows.h>
#include <wincrypt.h>
#include <softpub.h>
#include <wintrust.h>

// Ask Windows for the publisher of the *verified* signer. Do not inspect
// a second signature, a timestamp authority or a filename. Renewal with
// the same organization does not require a new certificate thumbprint.
enum class Publisher { Nvidia, AMD };
static bool trusted_library(const wchar_t *path,Publisher vendor,HANDLE file){
    WINTRUST_FILE_INFO fi={sizeof fi,path,file,nullptr};
    GUID action=WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_DATA wd={};
    wd.cbStruct=sizeof wd;
    wd.dwUIChoice=WTD_UI_NONE;
    wd.fdwRevocationChecks=WTD_REVOKE_NONE;
    wd.dwUnionChoice=WTD_CHOICE_FILE;wd.pFile=&fi;
    wd.dwStateAction=WTD_STATEACTION_VERIFY;
    bool allowed=false;
    if(WinVerifyTrust(nullptr,&action,&wd)==ERROR_SUCCESS && wd.hWVTStateData){
        auto data=WTHelperProvDataFromStateData(wd.hWVTStateData);
        auto signer=data?WTHelperGetProvSignerFromChain(data,0,FALSE,0):nullptr;
        auto leaf=signer && signer->csCertChain && signer->pasCertChain ? signer->pasCertChain[0].pCert:nullptr;
        const wchar_t *expected=vendor==Publisher::Nvidia?L"NVIDIA Corporation":L"Advanced Micro Devices";
        wchar_t name[128]={};
        if(leaf && CertGetNameStringW(leaf,CERT_NAME_ATTR_TYPE,0,(void*)szOID_ORGANIZATION_NAME,
                                      name,_countof(name))==wcslen(expected)+1)
            allowed=!wcscmp(name,expected);
    }
    wd.dwStateAction=WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr,&action,&wd);
    return allowed;
}
// Keep the verified bytes read-locked for the lifetime of this helper,
// including SDK loads deferred until the first frame.
static int pin_library(const wchar_t *path,Publisher vendor){
    static HANDLE files[12];
    static unsigned count;
    if(count>=_countof(files))return 0;
    HANDLE h=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE)return 0;
    if(!trusted_library(path,vendor,h)){CloseHandle(h);return 0;}
    files[count++]=h;
    return 1;
}
