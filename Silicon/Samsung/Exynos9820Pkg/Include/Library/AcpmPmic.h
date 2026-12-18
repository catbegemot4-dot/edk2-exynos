#ifndef _ACPM_PMIC_H_
#define _ACPM_PMIC_H_

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>

#define ACPM_SRAM_BASE   0x02039000ULL
#define ACPM_INIT_OFFSET 0x00007000ULL
#define APM_MBOX_BASE    0x15900000ULL
#define APM_INTGR0       0x0008
#define APM_INTCR1       0x0020
#define APM_INTSR1       0x0028

typedef struct {
  UINT32 Plugins;
  UINT32 NumPlugins;
  UINT32 IpcChannels;
  UINT32 NumIpcChannels;
} ACPM_FRAMEWORK_HDR;

typedef struct {
  UINT32 Id;
  UINT32 Field;
  INT32  Owner;
  UINT32 Type;
  UINT32 RxRear;
  UINT32 RxFront;
  UINT32 RxBase;
  UINT32 RxIndrBuf;
  UINT32 RxIndrBufBase;
  UINT32 RxIndrBufSize;
  UINT32 TxRear;
  UINT32 TxFront;
  UINT32 TxBase;
  UINT32 QLen;
  UINT32 QElemSize;
  UINT32 Credit;
  UINT32 MboxAddr;
  UINT32 ApPoll;
} ACPM_IPC_CHANNEL;

STATIC EFI_STATUS AcpmPmicWriteReg(IN UINT8 Channel, IN UINT8 Type, IN UINT8 Reg, IN UINT8 Val) {
  ACPM_FRAMEWORK_HDR *Fw = (ACPM_FRAMEWORK_HDR *)(UINTN)(ACPM_SRAM_BASE + ACPM_INIT_OFFSET);
  if (Fw->IpcChannels == 0 || Fw->IpcChannels >= 0x30000 || Fw->NumIpcChannels == 0 || Fw->NumIpcChannels > 32) {
    return EFI_NOT_FOUND;
  }
  ACPM_IPC_CHANNEL *Chs = (ACPM_IPC_CHANNEL *)(UINTN)(ACPM_SRAM_BASE + Fw->IpcChannels);
  ACPM_IPC_CHANNEL *Ch = &Chs[0]; // Channel 0 is ACPM MFD / PMIC

  UINT32 Front = MmioRead32(ACPM_SRAM_BASE + Ch->RxFront);
  UINT32 Rear  = MmioRead32(ACPM_SRAM_BASE + Ch->RxRear);
  UINT32 Next  = (Front + 1 >= Ch->QLen) ? 0 : (Front + 1);
  if (Next == Rear || Ch->QLen == 0 || Ch->QElemSize < 8) return EFI_DEVICE_ERROR;

  UINT32 Cmd0 = ((UINT32)(Type & 0xF) << 8) | (UINT32)Reg | ((UINT32)(Channel & 0xF) << 12) | (1U << 16);
  UINT32 Cmd1 = 1U /* FUNC_WRITE */ | ((UINT32)Val << 8);

  UINTN SlotAddr = (UINTN)(ACPM_SRAM_BASE + Ch->RxBase + (Front * Ch->QElemSize));
  MmioWrite32(SlotAddr + 0, Cmd0);
  MmioWrite32(SlotAddr + 4, Cmd1);
  if (Ch->QElemSize >= 16) {
    MmioWrite32(SlotAddr + 8, 0);
    MmioWrite32(SlotAddr + 12, 0);
  }

  MmioWrite32(APM_MBOX_BASE + APM_INTCR1, (1U << Ch->Id));
  MmioWrite32(ACPM_SRAM_BASE + Ch->RxFront, Next);
  MmioWrite32(APM_MBOX_BASE + APM_INTGR0, (1U << Ch->Id) << 16);

  UINTN T = 5000;
  while (T--) {
    if (MmioRead32(APM_MBOX_BASE + APM_INTSR1) & (1U << Ch->Id)) {
      MmioWrite32(APM_MBOX_BASE + APM_INTCR1, (1U << Ch->Id));
      return EFI_SUCCESS;
    }
    MicroSecondDelay(10);
  }
  return EFI_TIMEOUT;
}

#endif
