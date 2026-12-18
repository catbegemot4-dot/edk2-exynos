#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/AcpmPmic.h>
#include <Protocol/MmcHost.h>
#include <Protocol/DevicePath.h>

#define DWMMC2_BASE 0x13D00000ULL
#define GPA1_CON    0x15850020ULL
#define GPA1_DAT    0x15850024ULL
#define GPC2_CON    0x13C40040ULL
#define GPC2_PUD    0x13C40048ULL
#define GPC2_DRV    0x13C4004CULL

#pragma pack(1)
typedef struct { VENDOR_DEVICE_PATH Vendor; EFI_DEVICE_PATH_PROTOCOL End; } SD_DP;
#pragma pack()

STATIC SD_DP mDp = {
  { { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof(VENDOR_DEVICE_PATH), 0 } }, { 0x7A1D3B09, 0x9820, 0x4C33, { 0x9E, 0x12, 0x4F, 0x5A, 0x6B, 0x7C, 0x8D, 0x9E } } },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof(EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

STATIC BOOLEAN EFIAPI IsCardPresent(IN EFI_MMC_HOST_PROTOCOL *T) {
  return ((MmioRead32(DWMMC2_BASE + 0x50) & 1U) == 0) || ((MmioRead32(GPA1_DAT) & (1U << 5)) == 0);
}
STATIC BOOLEAN EFIAPI IsReadOnly(IN EFI_MMC_HOST_PROTOCOL *T) { return FALSE; }
STATIC EFI_STATUS EFIAPI BuildDevicePath(IN EFI_MMC_HOST_PROTOCOL *T, OUT EFI_DEVICE_PATH_PROTOCOL **D) {
  if (!D) return EFI_INVALID_PARAMETER; *D = (EFI_DEVICE_PATH_PROTOCOL *)&mDp; return EFI_SUCCESS;
}

STATIC EFI_STATUS UpdClk(VOID) {
  UINTN T = 10000;
  MmioWrite32(DWMMC2_BASE + 0x28, 0);
  MmioWrite32(DWMMC2_BASE + 0x2C, (1U << 31) | (1U << 21) | (1U << 13));
  while ((MmioRead32(DWMMC2_BASE + 0x2C) & (1U << 31)) && T--) MicroSecondDelay(5);
  return T ? EFI_SUCCESS : EFI_TIMEOUT;
}

STATIC EFI_STATUS EFIAPI SetIos(IN EFI_MMC_HOST_PROTOCOL *T, IN UINT32 Freq, IN UINT32 Width, IN UINT32 Mode) {
  MmioWrite32(DWMMC2_BASE + 0x10, 0); UpdClk();
  MmioWrite32(DWMMC2_BASE + 0x08, (Freq > 0 && Freq <= 400000) ? 62U : 1U);
  MmioWrite32(DWMMC2_BASE + 0x0C, 0);
  MmioWrite32(DWMMC2_BASE + 0x18, (Width == 4) ? 1U : 0U);
  MmioWrite32(DWMMC2_BASE + 0xA8, (3U << 16) | 1U);
  UpdClk(); MmioWrite32(DWMMC2_BASE + 0x10, 1U); return UpdClk();
}

STATIC EFI_STATUS EFIAPI NotifyState(IN EFI_MMC_HOST_PROTOCOL *T, IN MMC_STATE S) {
  if (S == MmcHwInitializationState) {
    UINTN C = 10000;
    AcpmPmicWriteReg(0, 1, 0x47, 0xF8); AcpmPmicWriteReg(0, 1, 0x54, 0xF8); gBS->Stall(15000);
    MmioWrite32(GPC2_CON, 0x00222222U); MmioWrite32(GPC2_PUD, 0x00000FFCU); MmioWrite32(GPC2_DRV, 0x00000AAAU);
    MmioWrite32(DWMMC2_BASE + 0x04, 1);
    MmioOr32(DWMMC2_BASE + 0x00, 7U);
    while ((MmioRead32(DWMMC2_BASE + 0x00) & 7U) && C--) MicroSecondDelay(5);
    MmioWrite32(DWMMC2_BASE + 0x80, 0); MmioWrite32(DWMMC2_BASE + 0x24, 0);
    MmioWrite32(DWMMC2_BASE + 0x44, 0xFFFFFFFF); MmioWrite32(DWMMC2_BASE + 0x14, 0xFFFFFFFF);
    MmioWrite32(DWMMC2_BASE + 0x4C, (2U << 28) | (31U << 16) | 32U);
    SetIos(T, 400000, 1, 0);
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI SendCommand(IN EFI_MMC_HOST_PROTOCOL *T, IN MMC_CMD Cmd, IN UINT32 Arg) {
  UINT32 Idx = MMC_GET_INDX(Cmd), Flg = (1U << 31) | (1U << 29) | Idx;
  UINTN C = 50000;
  if (Idx == 0) Flg |= (1U << 15);
  Flg |= (Idx == 12) ? (1U << 14) : (1U << 13);
  if (Cmd & MMC_CMD_WAIT_RESPONSE) {
    Flg |= (1U << 6);
    if (Cmd & MMC_CMD_LONG_RESPONSE) Flg |= (1U << 7);
    if (!(Cmd & MMC_CMD_NO_CRC_RESPONSE)) Flg |= (1U << 8);
  }
  if (Idx == 17 || Idx == 18 || Idx == 51) Flg |= (1U << 9);
  else if (Idx == 24 || Idx == 25) Flg |= (1U << 9) | (1U << 10);
  MmioWrite32(DWMMC2_BASE + 0x44, 0xFFFFFFFF); MmioWrite32(DWMMC2_BASE + 0x28, Arg); MmioWrite32(DWMMC2_BASE + 0x2C, Flg);
  while (C--) {
    UINT32 Sts = MmioRead32(DWMMC2_BASE + 0x44);
    if (Sts & 0xBFC0U) return EFI_DEVICE_ERROR;
    if (Sts & (1U << 2)) { MmioWrite32(DWMMC2_BASE + 0x44, 1U << 2); return EFI_SUCCESS; }
    MicroSecondDelay(5);
  }
  return EFI_TIMEOUT;
}

STATIC EFI_STATUS EFIAPI ReceiveResponse(IN EFI_MMC_HOST_PROTOCOL *T, IN MMC_RESPONSE_TYPE Type, OUT UINT32 *B) {
  if (!B) return EFI_INVALID_PARAMETER;
  B[0] = MmioRead32(DWMMC2_BASE + 0x30);
  if (Type == MMC_RESPONSE_TYPE_R2) { B[1] = MmioRead32(DWMMC2_BASE + 0x34); B[2] = MmioRead32(DWMMC2_BASE + 0x38); B[3] = MmioRead32(DWMMC2_BASE + 0x3C); }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ReadBlockData(IN EFI_MMC_HOST_PROTOCOL *T, IN EFI_LBA Lba, IN UINTN Len, OUT UINT32 *B) {
  UINTN W = Len / 4, I = 0, C = 200000;
  MmioWrite32(DWMMC2_BASE + 0x1C, (Len >= 512) ? 512 : (UINT32)Len); MmioWrite32(DWMMC2_BASE + 0x20, (UINT32)Len);
  while (I < W && C--) {
    if (MmioRead32(DWMMC2_BASE + 0x44) & 0xBFC0U) return EFI_DEVICE_ERROR;
    if (!(MmioRead32(DWMMC2_BASE + 0x48) & (1U << 2))) B[I++] = MmioRead32(DWMMC2_BASE + 0x200); else MicroSecondDelay(2);
  }
  MmioWrite32(DWMMC2_BASE + 0x44, 0xFFFFFFFF); return (I == W) ? EFI_SUCCESS : EFI_TIMEOUT;
}

STATIC EFI_STATUS EFIAPI WriteBlockData(IN EFI_MMC_HOST_PROTOCOL *T, IN EFI_LBA Lba, IN UINTN Len, IN UINT32 *B) {
  UINTN W = Len / 4, I = 0, C = 200000;
  MmioWrite32(DWMMC2_BASE + 0x1C, (Len >= 512) ? 512 : (UINT32)Len); MmioWrite32(DWMMC2_BASE + 0x20, (UINT32)Len);
  while (I < W && C--) {
    if (MmioRead32(DWMMC2_BASE + 0x44) & 0xBFC0U) return EFI_DEVICE_ERROR;
    if (!(MmioRead32(DWMMC2_BASE + 0x48) & (1U << 3))) MmioWrite32(DWMMC2_BASE + 0x200, B[I++]); else MicroSecondDelay(2);
  }
  MmioWrite32(DWMMC2_BASE + 0x44, 0xFFFFFFFF); return (I == W) ? EFI_SUCCESS : EFI_TIMEOUT;
}

STATIC EFI_MMC_HOST_PROTOCOL mHost = { MMC_HOST_PROTOCOL_REVISION, IsCardPresent, IsReadOnly, BuildDevicePath, NotifyState, SendCommand, ReceiveResponse, ReadBlockData, WriteBlockData, SetIos, NULL };

EFI_STATUS EFIAPI ExynosDwMmcDxeEntryPoint(IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable) {
  EFI_HANDLE H = NULL;
  MmioAnd32(GPA1_CON, ~(0xFU << 20));
  return gBS->InstallMultipleProtocolInterfaces(&H, &gEfiDevicePathProtocolGuid, &mDp, &gEmbeddedMmcHostProtocolGuid, &mHost, NULL);
}
