/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
/* Complete WBF gallery only. Never send a subject-filtered query to this IOCTL. */
#define IOCTL_ELISH_FP_SYNC_GALLERY CTL_CODE(0x44,0x809,0,0)
#define ELISH_FP_GALLERY_MAX 25u
typedef struct {
    unsigned int PayloadSize,Count;
    unsigned int Fingers[ELISH_FP_GALLERY_MAX];
} ELISH_FP_GALLERY;
