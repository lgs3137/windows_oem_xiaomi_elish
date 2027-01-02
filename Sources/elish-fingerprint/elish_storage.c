/* SPDX-License-Identifier: Apache-2.0 */
/* Retain Microsoft's access-controlled WBF database implementation. Synchronize
 * only the complete gallery to this device's isolated Windows TA group. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#ifndef ARGUMENT_PRESENT
#define ARGUMENT_PRESENT(p) ((p)!=NULL)
#endif
#include <winbio_adapter.h>
#include <stdint.h>
#include <string.h>
#include "elish_record.h"
#include "elish_storage_wire.h"
static INIT_ONCE Once=INIT_ONCE_STATIC_INIT;
static PWINBIO_STORAGE_INTERFACE Original;
static WINBIO_STORAGE_INTERFACE Interface;
static HRESULT LoadStatus=E_FAIL;
static BOOL NoRecords(HRESULT h)
{
    return h==WINBIO_E_DATABASE_NO_RESULTS||h==WINBIO_E_DATABASE_NO_SUCH_RECORD||h==WINBIO_E_DATABASE_NO_MORE_RECORDS;
}
static HRESULT Sync(PWINBIO_PIPELINE p)
{
    ELISH_FP_GALLERY gallery={sizeof(gallery),0,{0}};
    ULONG index=0;SIZE_T count=0;DWORD bytes=0;OVERLAPPED ov={0};BOOL ok;HRESULT hr;
    if(!p||!p->SensorHandle)return E_INVALIDARG;
    hr=Original->QueryByContent(p,WINBIO_SUBTYPE_ANY,&index,1);
    if(FAILED(hr)&&!NoRecords(hr))return hr;
    if(SUCCEEDED(hr)) {
        hr=Original->GetRecordCount(p,&count);
        if(FAILED(hr))return hr;
        if(count>ELISH_FP_GALLERY_MAX)return WINBIO_E_DATABASE_CORRUPTED;
        if(count) {
            hr=Original->FirstRecord(p);
            while(SUCCEEDED(hr)) {
                WINBIO_STORAGE_RECORD record={0};ELISH_RECORD_HEADER identity;
                hr=Original->GetCurrentRecord(p,&record);if(FAILED(hr))return hr;
                if(gallery.Count>=count||!ElishRecordRead(record.TemplateBlob,record.TemplateBlobSize,&identity))return WINBIO_E_DATABASE_CORRUPTED;
                /* Goodix uniqueness is checked by the device. FPC finger IDs
                 * are local to each opaque database and can legitimately repeat. */
                gallery.Fingers[gallery.Count++]=identity.FingerId;
                hr=Original->NextRecord(p);
            }
            if(!NoRecords(hr))return hr;
        }
        if(gallery.Count!=count)return WINBIO_E_DATABASE_CORRUPTED;
    }
    ov.hEvent=CreateEventW(NULL,TRUE,FALSE,NULL);if(!ov.hEvent)return HRESULT_FROM_WIN32(GetLastError());
    ok=DeviceIoControl(p->SensorHandle,IOCTL_ELISH_FP_SYNC_GALLERY,&gallery,sizeof(gallery),NULL,0,&bytes,&ov);
    if(!ok&&GetLastError()==ERROR_IO_PENDING)ok=GetOverlappedResult(p->SensorHandle,&ov,&bytes,TRUE);
    hr=ok?S_OK:HRESULT_FROM_WIN32(GetLastError());CloseHandle(ov.hEvent);return hr;
}
static HRESULT WINAPI Delete(PWINBIO_PIPELINE p,PWINBIO_IDENTITY id,WINBIO_BIOMETRIC_SUBTYPE sub)
{
    HRESULT hr=Original->DeleteRecord(p,id,sub);

    return SUCCEEDED(hr)?Sync(p):hr;
}
static HRESULT WINAPI Open(PWINBIO_PIPELINE p,PWINBIO_UUID id,LPCWSTR path,LPCWSTR connection)
{
    HRESULT hr=Original->OpenDatabase(p,id,path,connection);

    if(SUCCEEDED(hr)) {
        hr=Sync(p);

        if(FAILED(hr))(void)Original->CloseDatabase(p);
    }
    return hr;
}
static BOOL CALLBACK Initialize(PINIT_ONCE once,PVOID parameter,PVOID* context)
{
    WCHAR path[MAX_PATH];HMODULE module;PWINBIO_QUERY_STORAGE_INTERFACE_FN query;
    UNREFERENCED_PARAMETER(once);UNREFERENCED_PARAMETER(parameter);UNREFERENCED_PARAMETER(context);
    if(!GetSystemDirectoryW(path,MAX_PATH))return TRUE;
    if(lstrlenW(path)>MAX_PATH-40)return TRUE;
    lstrcatW(path,L"\\WinBioPlugins\\WinBioStorageAdapter.dll");
    module=LoadLibraryExW(path,NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);if(!module){LoadStatus=HRESULT_FROM_WIN32(GetLastError());return TRUE;}
    query=(PWINBIO_QUERY_STORAGE_INTERFACE_FN)(void*)GetProcAddress(module,"WbioQueryStorageInterface");
    if(!query){LoadStatus=HRESULT_FROM_WIN32(GetLastError());return TRUE;}
    LoadStatus=query(&Original);if(FAILED(LoadStatus))return TRUE;
    if(!Original||Original->Size>sizeof(Interface)||Original->Size<FIELD_OFFSET(WINBIO_STORAGE_INTERFACE,ControlUnitPrivileged)+sizeof(void*)||
       !Original->OpenDatabase||!Original->DeleteRecord||!Original->QueryBySubject||!Original->QueryByContent||!Original->GetRecordCount||!Original->FirstRecord||!Original->NextRecord||!Original->GetCurrentRecord||
       !Original->ClearContext||!Original->GetDataFormat||!Original->GetDatabaseSize||!Original->CloseDatabase) {
        LoadStatus=E_NOINTERFACE;return TRUE;
    }
    CopyMemory(&Interface,Original,Original->Size);
    {GUID id={0xe1158250,0x0103,0x454e,{0x89,0x47,0xc6,0x31,0x0b,0x61,0x01,0x17}};Interface.AdapterId=id;}
    Interface.DeleteRecord=Delete;Interface.OpenDatabase=Open;
    LoadStatus=S_OK;return TRUE;
}
#pragma comment(linker,"/EXPORT:WbioQueryStorageInterface")
HRESULT WINAPI WbioQueryStorageInterface(PWINBIO_STORAGE_INTERFACE* result)
{

    if(!result)return E_POINTER;*result=NULL;
    if(!InitOnceExecuteOnce(&Once,Initialize,NULL,NULL))return HRESULT_FROM_WIN32(GetLastError());
    if(SUCCEEDED(LoadStatus))*result=&Interface;return LoadStatus;
}
