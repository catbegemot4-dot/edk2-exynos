#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/ArmLib.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Protocol/UfsHostController.h>
#include <Protocol/UfsHostControllerPlatform.h>
#include <Protocol/DevicePath.h>
#include <Protocol/DriverBinding.h>
#include "ufs-cal-9820.h"

#define UFS_HCI_BASE    0x13D60000ULL
#define UFS_VS_BASE     0x13D61100ULL
#define UFS_PMA_BASE    0x13D64000ULL
#define UFS_UNIPRO_BASE 0x13D50000ULL

#pragma pack(1)
typedef struct { VENDOR_DEVICE_PATH Vendor; EFI_DEVICE_PATH_PROTOCOL End; } UFS_DP;
#pragma pack()

STATIC UFS_DP mDp = {
  { { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof(VENDOR_DEVICE_PATH), 0 } }, { 0x8B2E4C10, 0x9820, 0x4A11, { 0xB8, 0xC3, 0x7F, 0x1E, 0x2D, 0x3A, 0x4B, 0x5C } } },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof(EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

STATIC EFI_HANDLE mUfsHandle = NULL;
STATIC VOID *mReg = NULL;
STATIC struct uic_pwr_mode mPmd = { 2, 3, 1, 2 };
STATIC struct ufs_cal_param mCalParam;

STATIC VOID UicCmd(IN UINT32 Op, IN UINT32 Arg1, IN UINT32 Arg2, IN OUT UINT32 *Arg3) {
  UINTN T = 10000;
  MmioWrite32(UFS_HCI_BASE + 0x20, 1U << 10);
  MmioWrite32(UFS_HCI_BASE + 0x94, Arg1);
  MmioWrite32(UFS_HCI_BASE + 0x98, Arg2);
  MmioWrite32(UFS_HCI_BASE + 0x9C, Arg3 ? *Arg3 : 0);
  MmioWrite32(UFS_HCI_BASE + 0x90, Op);
  while (!(MmioRead32(UFS_HCI_BASE + 0x20) & (1U << 10)) && T--) MicroSecondDelay(5);
  MmioWrite32(UFS_HCI_BASE + 0x20, 1U << 10);
  if (Arg3) *Arg3 = MmioRead32(UFS_HCI_BASE + 0x9C);
}

void ufs_lld_dme_set(void *h, u32 addr, u32 val) { UicCmd(0x02, addr, 0, &val); }
void ufs_lld_dme_get(void *h, u32 addr, u32 *val) { UicCmd(0x01, addr, 0, val); }
void ufs_lld_dme_peer_set(void *h, u32 addr, u32 val) { UicCmd(0x04, addr, 0, &val); }

void ufs_lld_pma_write(void *h, u32 val, u32 addr) {
  UINT32 R = MmioRead32(UFS_VS_BASE + 0xB0);
  MmioWrite32(UFS_VS_BASE + 0xB0, R & ~(1U << 3));
  MmioWrite32(UFS_PMA_BASE + addr, val);
  MmioWrite32(UFS_VS_BASE + 0xB0, R | (1U << 3));
}

u32 ufs_lld_pma_read(void *h, u32 addr) {
  UINT32 R = MmioRead32(UFS_VS_BASE + 0xB0);
  MmioWrite32(UFS_VS_BASE + 0xB0, R & ~(1U << 3));
  UINT32 V = MmioRead32(UFS_PMA_BASE + addr);
  MmioWrite32(UFS_VS_BASE + 0xB0, R | (1U << 3));
  return V;
}

void ufs_lld_unipro_write(void *h, u32 val, u32 addr) { MmioWrite32(UFS_UNIPRO_BASE + addr, val); }
void ufs_lld_udelay(u32 val) { MicroSecondDelay(val); }
void ufs_lld_usleep_delay(u32 min, u32 max) { MicroSecondDelay(min); }
unsigned long ufs_lld_get_time_count(unsigned long offset) { return (unsigned long)(GetTimeInNanoSecond(GetPerformanceCounter()) / 1000000ULL); }
unsigned long ufs_lld_calc_timeout(const unsigned int ms) { return (unsigned long)(GetTimeInNanoSecond(GetPerformanceCounter()) / 1000000ULL) + ms; }

STATIC EFI_STATUS EFIAPI GetBar(IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL *T, OUT UINTN *B) { if (!B) return EFI_INVALID_PARAMETER; *B = (UINTN)UFS_HCI_BASE; return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI AllocBuf(IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL *T, IN EFI_ALLOCATE_TYPE Ty, IN EFI_MEMORY_TYPE M, IN UINTN P, OUT VOID **H, IN UINT64 A) {
  EFI_PHYSICAL_ADDRESS Addr = 0xFFFFFFFFULL;
  if (!H) return EFI_INVALID_PARAMETER;
  EFI_STATUS S = gBS->AllocatePages(AllocateMaxAddress, M, P, &Addr);
  if (!EFI_ERROR(S)) { *H = (VOID *)(UINTN)Addr; ZeroMem(*H, EFI_PAGES_TO_SIZE(P)); }
  return S;
}
STATIC EFI_STATUS EFIAPI FreeBuf(IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL *T, IN UINTN P, IN VOID *H) { return H ? gBS->FreePages((EFI_PHYSICAL_ADDRESS)(UINTN)H, P) : EFI_INVALID_PARAMETER; }
STATIC EFI_STATUS EFIAPI Map(IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL *T, IN EDKII_UFS_HOST_CONTROLLER_OPERATION O, IN VOID *H, IN OUT UINTN *B, OUT EFI_PHYSICAL_ADDRESS *D, OUT VOID **M) {
  if (!H || !B || !D || !M) return EFI_INVALID_PARAMETER;
  WriteBackInvalidateDataCacheRange(H, *B); *D = (EFI_PHYSICAL_ADDRESS)(UINTN)H; *M = NULL; return EFI_SUCCESS;
}
STATIC EFI_STATUS EFIAPI Unmap(IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL *T, IN VOID *M) { return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI Flush(IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL *T) { ArmDataSynchronizationBarrier(); return EFI_SUCCESS; }

STATIC VOID ExynosPrepDoorbell(IN UINT32 Mask) {
  UINT64 Base = ((UINT64)MmioRead32(UFS_HCI_BASE + 0x54) << 32) | MmioRead32(UFS_HCI_BASE + 0x50);
  UINT32 Nexus = MmioRead32(UFS_VS_BASE + 0x40);
  if (!Base || !Mask) return;
  for (UINT32 S = 0; S < 32; S++) {
    if (Mask & (1U << S)) {
      UINT8 *Utrd = (UINT8 *)(UINTN)(Base + S * 32);
      WriteBackInvalidateDataCacheRange(Utrd, 32);
      UINT64 Ucd = ((UINT64)(*(UINT32 *)(Utrd + 20)) << 32) | (*(UINT32 *)(Utrd + 16));
      if (Ucd) {
        WriteBackInvalidateDataCacheRange((VOID *)(UINTN)Ucd, 64);
        if (((*(UINT8 *)(UINTN)Ucd) & 0x3F) == 0x01) Nexus |= (1U << S); else Nexus &= ~(1U << S);
        WriteBackInvalidateDataCacheRange((VOID *)(UINTN)Ucd, 512);
      }
      WriteBackInvalidateDataCacheRange(Utrd, 32);
    }
  }
  MmioWrite32(UFS_VS_BASE + 0x40, Nexus);
  ArmDataSynchronizationBarrier();
}

STATIC VOID ExynosSyncUtrlCache(VOID) {
  UINT64 Base = ((UINT64)MmioRead32(UFS_HCI_BASE + 0x54) << 32) | MmioRead32(UFS_HCI_BASE + 0x50);
  if (Base < 0x80000000ULL || Base >= 0x100000000ULL) return;
  WriteBackInvalidateDataCacheRange((VOID *)(UINTN)Base, 32 * 32);
  for (UINT32 S = 0; S < 32; S++) {
    UINT8 *Utrd = (UINT8 *)(UINTN)(Base + S * 32);
    UINT64 Ucd = ((UINT64)(*(UINT32 *)(Utrd + 20)) << 32) | (*(UINT32 *)(Utrd + 16));
    if (Ucd >= 0x80000000ULL && Ucd < 0x100000000ULL) {
      WriteBackInvalidateDataCacheRange((VOID *)(UINTN)Ucd, 1024);
      UINT16 PrdtLen = *(UINT16 *)(Utrd + 26);
      if (PrdtLen > 0 && PrdtLen <= 16) {
        for (UINT16 PIdx = 0; PIdx < PrdtLen; PIdx++) {
          UINT8 *Prdt = (UINT8 *)(UINTN)(Ucd + 0x100 + PIdx * 16);
          UINT64 DataAddr = ((UINT64)(*(UINT32 *)(Prdt + 4)) << 32) | (*(UINT32 *)(Prdt + 0));
          UINT32 DataBytes = ((*(UINT32 *)(Prdt + 12)) & 0x3FFFF) + 1;
          if (DataAddr >= 0x80000000ULL && DataAddr < 0x100000000ULL && DataBytes <= 0x100000) {
            WriteBackInvalidateDataCacheRange((VOID *)(UINTN)DataAddr, DataBytes);
          }
        }
      }
    }
  }
}

STATIC EFI_STATUS EFIAPI MmioRd(IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL *T, IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH W, IN UINT64 O, IN UINTN C, IN OUT VOID *B) {
  if ((O == 0x20 && (MmioRead32(UFS_HCI_BASE + 0x20) & 0x1U)) || O == 0x60) ExynosSyncUtrlCache();
  UINTN A = (UINTN)(UFS_HCI_BASE + O); if (!B) return EFI_INVALID_PARAMETER;
  for (UINTN i = 0; i < C; i++) {
    if (W == EfiUfsHcWidthUint8) ((UINT8*)B)[i] = MmioRead8(A + i);
    else if (W == EfiUfsHcWidthUint16) ((UINT16*)B)[i] = MmioRead16(A + i*2);
    else if (W == EfiUfsHcWidthUint32) ((UINT32*)B)[i] = MmioRead32(A + i*4);
    else if (W == EfiUfsHcWidthUint64) ((UINT64*)B)[i] = MmioRead64(A + i*8);
    else return EFI_INVALID_PARAMETER;
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI MmioWr(IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL *T, IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH W, IN UINT64 O, IN UINTN C, IN OUT VOID *B) {
  UINTN A = (UINTN)(UFS_HCI_BASE + O); if (!B) return EFI_INVALID_PARAMETER;
  if (O == 0x60 && W == EfiUfsHcWidthUint32 && C == 1) ExynosPrepDoorbell(*(UINT32 *)B);
  for (UINTN i = 0; i < C; i++) {
    if (W == EfiUfsHcWidthUint8) MmioWrite8(A + i, ((UINT8*)B)[i]);
    else if (W == EfiUfsHcWidthUint16) MmioWrite16(A + i*2, ((UINT16*)B)[i]);
    else if (W == EfiUfsHcWidthUint32) MmioWrite32(A + i*4, ((UINT32*)B)[i]);
    else if (W == EfiUfsHcWidthUint64) MmioWrite64(A + i*8, ((UINT64*)B)[i]);
    else return EFI_INVALID_PARAMETER;
  }
  return EFI_SUCCESS;
}

STATIC EDKII_UFS_HOST_CONTROLLER_PROTOCOL mHc = { GetBar, AllocBuf, FreeBuf, Map, Unmap, Flush, MmioRd, MmioWr };

STATIC EFI_STATUS EFIAPI PlatCb(IN EFI_HANDLE H, IN EDKII_UFS_HC_PLATFORM_CALLBACK_PHASE Phase, IN OUT VOID *Data) {
  ARM_SMC_ARGS SmcArgs;
  if (Phase == EdkiiUfsHcPostHce) {
    ZeroMem(&SmcArgs, sizeof(SmcArgs)); SmcArgs.Arg0 = 0xC2001850ULL; ArmCallSmc(&SmcArgs);
    ZeroMem(&SmcArgs, sizeof(SmcArgs)); SmcArgs.Arg0 = 0xC2001810ULL; ArmCallSmc(&SmcArgs);
    MmioAnd32(UFS_VS_BASE + 0xB0, ~(1U << 4));
    MmioWrite32(UFS_VS_BASE + 0xB4, 0xDE0);
    MmioOr32(UFS_VS_BASE + 0xD4, 1);
    MmioWrite32(UFS_VS_BASE + 0x114, 0x22);
    MmioWrite32(UFS_VS_BASE + 0x110, 0x1);
    MmioWrite32(UFS_VS_BASE + 0x60, 0xA);
    MmioWrite32(UFS_VS_BASE + 0x00, (1U << 31) | 12U);
    MmioWrite32(UFS_VS_BASE + 0x04, 12U);
    MmioWrite32(UFS_VS_BASE + 0x40, 0x00000000);
    MmioWrite32(UFS_VS_BASE + 0x44, 0xFFFFFFFF);
    MmioWrite32(UFS_VS_BASE + 0x6C, (1U << 31) | (3U << 27));
  } else if (Phase == EdkiiUfsHcPreLinkStartup) {
    ZeroMem(&mCalParam, sizeof(mCalParam));
    mCalParam.available_lane = 2;
    mCalParam.mclk_rate = 166000000;
    mCalParam.tbl = HOST_EMBD;
    mCalParam.board = BRD_ASB;
    mCalParam.evt_ver = 1;
    mCalParam.max_gear = 3;
    mCalParam.pmd = &mPmd;
    ufs_cal_init(&mCalParam, 0);
    ufs_cal_pre_link(&mCalParam);
  } else if (Phase == EdkiiUfsHcPostLinkStartup) {
    u32 RxL = 2, TxL = 2;
    ufs_lld_dme_get(NULL, (0x1540 << 16), &RxL);
    ufs_lld_dme_get(NULL, (0x1520 << 16), &TxL);
    mCalParam.connected_rx_lane = (u8)RxL;
    mCalParam.connected_tx_lane = (u8)TxL;
    ufs_cal_post_link(&mCalParam);
  }
  return EFI_SUCCESS;
}

STATIC EDKII_UFS_HC_PLATFORM_PROTOCOL mPlat = { EDKII_UFS_HC_PLATFORM_PROTOCOL_VERSION, NULL, PlatCb, EdkiiUfsCardRefClkFreq26Mhz };
STATIC VOID EFIAPI OnBind(IN EFI_EVENT E, IN VOID *C) { if (mUfsHandle) gBS->ConnectController(mUfsHandle, NULL, NULL, TRUE); }

EFI_STATUS EFIAPI ExynosUfsHcDxeEntryPoint(IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable) {
  EFI_EVENT Ev;
  EFI_STATUS S = gBS->InstallMultipleProtocolInterfaces(&mUfsHandle, &gEfiDevicePathProtocolGuid, &mDp, &gEdkiiUfsHostControllerProtocolGuid, &mHc, &gEdkiiUfsHcPlatformProtocolGuid, &mPlat, NULL);
  if (EFI_ERROR(S)) return S;
  gBS->ConnectController(mUfsHandle, NULL, NULL, TRUE);
  if (!EFI_ERROR(gBS->CreateEvent(EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnBind, NULL, &Ev))) gBS->RegisterProtocolNotify(&gEfiDriverBindingProtocolGuid, Ev, &mReg);
  return EFI_SUCCESS;
}
