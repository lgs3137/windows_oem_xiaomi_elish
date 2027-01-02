/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
/* WBF owns PayloadBlob. Keep our TA metadata inside TemplateBlob instead.
 * This wrapper is local to the Windows database and never sent to a TA. */
#define ELISH_RECORD_MAGIC 0x52465045u
#define ELISH_RECORD_VERSION 1u
#define ELISH_RECORD_MAX_DATABASE (8u * 1024u * 1024u)
typedef struct {
    uint32_t Magic,Version,TemplateId,FingerId,DatabaseBytes;
    uint8_t Reference[16]; /* installation-generated opaque WBF template reference */
} ELISH_RECORD_HEADER;
static inline int ElishRecordRead(const void* blob,size_t bytes,ELISH_RECORD_HEADER* header)
{
    if(!blob||!header||bytes<sizeof(*header))return 0;
    memcpy(header,blob,sizeof(*header));
    uint8_t nonzero=0;
    for(unsigned i=0;i<sizeof(header->Reference);i++)nonzero|=header->Reference[i];
    return header->Magic==ELISH_RECORD_MAGIC&&header->Version==ELISH_RECORD_VERSION&&
        nonzero&&header->TemplateId==0xe1158250u&&header->FingerId&&header->DatabaseBytes&&
        header->DatabaseBytes<=ELISH_RECORD_MAX_DATABASE&&header->DatabaseBytes==bytes-sizeof(*header);
}
