/* SPDX-License-Identifier: Apache-2.0 */
#include <windows.h>
#include <ntsecapi.h>
#include <bcrypt.h>
#include "elish_credentials.h"
static const WCHAR SecretName[]=L"L$ElishFingerprintV1";
static LONG Policy(PLSA_HANDLE handle)
{
    LSA_OBJECT_ATTRIBUTES a={0};HANDLE token;UCHAR data[256];DWORD bytes;BOOL system=FALSE;
    if(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) {
        if(GetTokenInformation(token,TokenUser,data,sizeof(data),&bytes))
            system=IsWellKnownSid(((TOKEN_USER*)data)->User.Sid,WinLocalSystemSid);
        CloseHandle(token);
    }
    if(!system)return HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED);
    a.Length=sizeof(a);
    return (LONG)LsaOpenPolicy(NULL,&a,POLICY_GET_PRIVATE_INFORMATION|POLICY_CREATE_SECRET,handle);
}
static LSA_UNICODE_STRING Name(void)
{
    LSA_UNICODE_STRING n;n.Buffer=(PWSTR)SecretName;n.Length=(USHORT)(sizeof(SecretName)-sizeof(WCHAR));n.MaximumLength=sizeof(SecretName);return n;
}
static int Hex(WCHAR v) {return v>=L'0'&&v<=L'9'?v-L'0':v>=L'a'&&v<=L'f'?v-L'a'+10:-1;}
LONG ElishCredentialRead(ELISH_AUTH_CREDENTIAL* c)
{
    LSA_HANDLE policy=NULL;LSA_UNICODE_STRING name=Name(),*value=NULL;LONG status;UCHAR* p=(UCHAR*)c;
    ZeroMemory(c,sizeof(*c));status=Policy(&policy);if(status<0)return status;
    status=(LONG)LsaRetrievePrivateData(policy,&name,&value);
    if(status==(LONG)0xc0000034) {
        c->PayloadSize=sizeof(*c);status=(LONG)BCryptGenRandom(NULL,c->Secret,sizeof(c->Secret),BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        if(status>=0) {USHORT suffix;status=(LONG)BCryptGenRandom(NULL,(PUCHAR)&suffix,sizeof(suffix),BCRYPT_USE_SYSTEM_PREFERRED_RNG);c->UserId=0xe1150000u|suffix;}
        if(status>=0)status=ElishCredentialSave(c);
    } else if(status>=0) {
        if(value->Length!=sizeof(*c)*4u)status=(LONG)0xc000003e;
        else for(SIZE_T i=0;i<sizeof(*c);i++) {
            int high=Hex(value->Buffer[2*i]),low=Hex(value->Buffer[2*i+1]);
            if(high<0||low<0){status=(LONG)0xc000003e;break;}p[i]=(UCHAR)((high<<4)|low);
        }
        if(status>=0 && (c->PayloadSize!=sizeof(*c)||c->HandleBytes>ELISH_AUTH_HANDLE_BYTES||(c->UserId&0xffff0000u)!=0xe1150000u))status=(LONG)0xc000003e;
    }
    if(value){SecureZeroMemory(value->Buffer,value->Length);LsaFreeMemory(value);}
    LsaClose(policy);if(status<0)SecureZeroMemory(c,sizeof(*c));return status;
}
LONG ElishCredentialSave(const ELISH_AUTH_CREDENTIAL* c)
{
    static const WCHAR hex[]=L"0123456789abcdef";
    WCHAR text[sizeof(*c)*2];const UCHAR* p=(const UCHAR*)c;
    LSA_HANDLE policy=NULL;LSA_UNICODE_STRING name=Name(),value;LONG status=Policy(&policy);
    if(status<0)return status;
    for(SIZE_T i=0;i<sizeof(*c);i++){text[2*i]=hex[p[i]>>4];text[2*i+1]=hex[p[i]&15];}
    value.Buffer=text;value.Length=sizeof(text);value.MaximumLength=sizeof(text);
    status=(LONG)LsaStorePrivateData(policy,&name,&value);
    SecureZeroMemory(text,sizeof(text));LsaClose(policy);return status;
}
