#ifndef _CAL_COMPAT_H_
#define _CAL_COMPAT_H_
#include <Uefi.h>
typedef UINT8  u8;
typedef UINT16 u16;
typedef UINT32 u32;
typedef UINT64 u64;
typedef INT32  s32;
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
#endif
#endif
