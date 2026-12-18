#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/PrintLib.h>
#include <Library/SerialPortLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/AbsolutePointer.h>
#include <Protocol/DevicePath.h>
#include <Library/AcpmPmic.h>

#define GPP1_CON                0x10430020ULL
#define GPP1_PUD                0x10430028ULL
#define HSI2C_BASE              0x104B0000ULL
#define S6SY761_I2C_ADDR        0x48

#define HSI2C_CTL               0x00
#define HSI2C_FIFO_CTL          0x04
#define HSI2C_TRAILIG_CTL       0x08
#define HSI2C_INT_ENABLE        0x20
#define HSI2C_INT_STATUS        0x24
#define HSI2C_FIFO_STATUS       0x30
#define HSI2C_TX_DATA           0x34
#define HSI2C_RX_DATA           0x38
#define HSI2C_CONF              0x40
#define HSI2C_AUTO_CONF         0x44
#define HSI2C_TIMEOUT           0x48
#define HSI2C_TIMING_FS1        0x60
#define HSI2C_TIMING_FS2        0x64
#define HSI2C_TIMING_FS3        0x68
#define HSI2C_TIMING_SLA        0x6C
#define HSI2C_ADDR              0x70
#define USI_CON                 0xC4

#define HSI2C_FUNC_MODE_I2C     (1U << 0)
#define HSI2C_MASTER            (1U << 3)
#define HSI2C_RXCHON            (1U << 6)
#define HSI2C_TXCHON            (1U << 7)
#define HSI2C_SW_RST            (1U << 31)
#define HSI2C_RXFIFO_EN         (1U << 0)
#define HSI2C_TXFIFO_EN         (1U << 1)
#define HSI2C_MASTER_RUN        (1U << 31)
#define HSI2C_READ_WRITE        (1U << 16)
#define HSI2C_STOP_AFTER_TRANS  (1U << 17)
#define HSI2C_AUTO_MODE         (1U << 31)
#define HSI2C_RX_FIFO_EMPTY     (1U << 24)
#define HSI2C_INT_TRANSFER_DONE (1U << 7)
#define HSI2C_INT_ERR_MASK      ((1U << 12) | (1U << 13) | (1U << 14))

#define TOUCH_MAX_X             1080
#define TOUCH_MAX_Y             2280

#pragma pack(1)
typedef struct { VENDOR_DEVICE_PATH Vendor; EFI_DEVICE_PATH_PROTOCOL End; } TOUCH_DP;
#pragma pack()

STATIC TOUCH_DP mDp = {
  { { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof(VENDOR_DEVICE_PATH), 0 } }, { 0x9C3F5D21, 0x9820, 0x4B22, { 0xA9, 0xD4, 0x8E, 0x2F, 0x3A, 0x4B, 0x5C, 0x6D } } },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof(EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

STATIC EFI_ABSOLUTE_POINTER_MODE  mMode = { 0, 0, 0, TOUCH_MAX_X, TOUCH_MAX_Y, 0, 0 };
STATIC EFI_ABSOLUTE_POINTER_STATE mState;
STATIC BOOLEAN                    mChanged = FALSE;
STATIC EFI_EVENT                  mTimer = NULL;

STATIC VOID Hsi2cReset(VOID) {
  UINTN  T = 1000;
  MmioWrite32(HSI2C_BASE + USI_CON, 0x0);
  MmioOr32(HSI2C_BASE + HSI2C_CTL, HSI2C_SW_RST);
  while ((MmioRead32(HSI2C_BASE + HSI2C_CTL) & HSI2C_SW_RST) && T--) MicroSecondDelay(10);

  MmioWrite32(HSI2C_BASE + HSI2C_TIMING_FS1, 0x10101000);
  MmioWrite32(HSI2C_BASE + HSI2C_TIMING_FS2, 0x10101010);
  MmioWrite32(HSI2C_BASE + HSI2C_TIMING_FS3, 0x0000000A);
  MmioWrite32(HSI2C_BASE + HSI2C_TIMING_SLA, 0x00000010);

  MmioWrite32(HSI2C_BASE + HSI2C_CTL, HSI2C_FUNC_MODE_I2C | HSI2C_MASTER | HSI2C_RXCHON | HSI2C_TXCHON);
  MmioWrite32(HSI2C_BASE + HSI2C_TRAILIG_CTL, 0x0F);
  MmioWrite32(HSI2C_BASE + HSI2C_TIMEOUT, 0x00);
  MmioOr32(HSI2C_BASE + HSI2C_CONF, HSI2C_AUTO_MODE);
}

STATIC EFI_STATUS Hsi2cWrite(IN UINT8 *Tx, IN UINT16 TxLen, IN BOOLEAN SendStop) {
  UINT32 AutoConf, Stat;
  UINTN  T;

  MmioWrite32(HSI2C_BASE + HSI2C_INT_STATUS, 0xFFFFFFFF);
  MmioWrite32(HSI2C_BASE + HSI2C_INT_ENABLE, HSI2C_INT_TRANSFER_DONE | HSI2C_INT_ERR_MASK);
  MmioWrite32(HSI2C_BASE + HSI2C_FIFO_CTL, HSI2C_RXFIFO_EN | HSI2C_TXFIFO_EN | (1U << 4) | (1U << 16));
  MmioWrite32(HSI2C_BASE + HSI2C_ADDR, (0x7U << 24) | ((S6SY761_I2C_ADDR & 0x7F) << 10));

  AutoConf = TxLen | (SendStop ? HSI2C_STOP_AFTER_TRANS : 0);
  MmioWrite32(HSI2C_BASE + HSI2C_AUTO_CONF, AutoConf);
  for (UINT16 i = 0; i < TxLen; i++) MmioWrite32(HSI2C_BASE + HSI2C_TX_DATA, Tx[i]);
  MmioWrite32(HSI2C_BASE + HSI2C_AUTO_CONF, AutoConf | HSI2C_MASTER_RUN);

  T = 4000;
  while (T--) {
    Stat = MmioRead32(HSI2C_BASE + HSI2C_INT_STATUS);
    if (Stat & HSI2C_INT_ERR_MASK) { Hsi2cReset(); return EFI_DEVICE_ERROR; }
    if (Stat & HSI2C_INT_TRANSFER_DONE) { MmioWrite32(HSI2C_BASE + HSI2C_INT_STATUS, Stat); return EFI_SUCCESS; }
    MicroSecondDelay(5);
  }
  Hsi2cReset();
  return EFI_TIMEOUT;
}

STATIC EFI_STATUS Hsi2cReadReg(IN UINT8 Reg, OUT UINT8 *Rx, IN UINT16 RxLen) {
  UINT32 AutoConf, Stat;
  UINTN  T;
  EFI_STATUS St;

  // Phase 1: Write register address WITHOUT STOP (so Phase 2 issues Repeated-START)
  St = Hsi2cWrite(&Reg, 1, FALSE);
  if (EFI_ERROR(St)) return St;

  // Phase 2: Read RxLen bytes WITH STOP
  MmioWrite32(HSI2C_BASE + HSI2C_INT_STATUS, 0xFFFFFFFF);
  MmioWrite32(HSI2C_BASE + HSI2C_INT_ENABLE, HSI2C_INT_TRANSFER_DONE | HSI2C_INT_ERR_MASK);
  MmioWrite32(HSI2C_BASE + HSI2C_ADDR, (0x7U << 24) | ((S6SY761_I2C_ADDR & 0x7F) << 10));

  AutoConf = RxLen | HSI2C_READ_WRITE | HSI2C_STOP_AFTER_TRANS;
  MmioWrite32(HSI2C_BASE + HSI2C_AUTO_CONF, AutoConf | HSI2C_MASTER_RUN);

  for (UINT16 i = 0; i < RxLen; i++) {
    T = 4000;
    while ((MmioRead32(HSI2C_BASE + HSI2C_FIFO_STATUS) & HSI2C_RX_FIFO_EMPTY) && T--) {
      Stat = MmioRead32(HSI2C_BASE + HSI2C_INT_STATUS);
      if (Stat & HSI2C_INT_ERR_MASK) { Hsi2cReset(); return EFI_DEVICE_ERROR; }
      MicroSecondDelay(5);
    }
    if (T == 0) { Hsi2cReset(); return EFI_TIMEOUT; }
    Rx[i] = (UINT8)(MmioRead32(HSI2C_BASE + HSI2C_RX_DATA) & 0xFF);
  }
  MicroSecondDelay(20);
  MmioWrite32(HSI2C_BASE + HSI2C_INT_STATUS, 0xFFFFFFFF);
  return EFI_SUCCESS;
}

STATIC VOID EFIAPI PollTouch(IN EFI_EVENT Event, IN VOID *Ctx) {
  UINT8 Ev[8] = {0};
  if (EFI_ERROR(Hsi2cReadReg(0x60, Ev, 8))) return;
  if ((Ev[0] & 0x03) != 0x01) return;

  UINT8  TStat = (Ev[0] >> 6) & 0x03;
  UINT16 RawX = ((UINT16)Ev[1] << 4) | ((Ev[3] >> 4) & 0x0F);
  UINT16 RawY = ((UINT16)Ev[2] << 4) | (Ev[3] & 0x0F);
  UINT16 X = (RawX > TOUCH_MAX_X) ? (UINT16)((UINT32)RawX * TOUCH_MAX_X / 4096) : RawX;
  UINT16 Y = (RawY > TOUCH_MAX_Y) ? (UINT16)((UINT32)RawY * TOUCH_MAX_Y / 4096) : RawY;

  mState.CurrentX = X;
  mState.CurrentY = Y;
  if (TStat == 1 || TStat == 2) { mState.ActiveButtons = EFI_ABSP_TouchActive; mChanged = TRUE; }
  else if (TStat == 3) { mState.ActiveButtons = 0; mChanged = TRUE; }
}

STATIC EFI_STATUS EFIAPI TouchReset(IN EFI_ABSOLUTE_POINTER_PROTOCOL *This, IN BOOLEAN Ext) {
  UINT8 Cmd = 0x61;
  ZeroMem(&mState, sizeof(mState));
  mChanged = FALSE;
  Hsi2cWrite(&Cmd, 1, TRUE);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI TouchGetState(IN EFI_ABSOLUTE_POINTER_PROTOCOL *This, OUT EFI_ABSOLUTE_POINTER_STATE *State) {
  if (!State) return EFI_INVALID_PARAMETER;
  if (!mChanged) return EFI_NOT_READY;
  CopyMem(State, &mState, sizeof(mState));
  mChanged = FALSE;
  return EFI_SUCCESS;
}

STATIC VOID EFIAPI TouchWait(IN EFI_EVENT Event, IN VOID *Ctx) {
  if (mChanged) gBS->SignalEvent(Event);
}

STATIC EFI_ABSOLUTE_POINTER_PROTOCOL mAbs = { TouchReset, TouchGetState, NULL, &mMode };

EFI_STATUS EFIAPI S6sy761TouchDxeEntryPoint(IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable) {
  EFI_HANDLE H = NULL;
  UINT8 Cmd, Id[3] = {0};
  EFI_STATUS St;
  CHAR8 Buf[96];
  UINTN L;

  // Power on S2MPS19 LDO19M (0x58 = tsp_io 1.8V) & LDO27M (0x60 = tsp_avdd 3.0V)
  AcpmPmicWriteReg(0, 1, 0x58, 0xEC);
  AcpmPmicWriteReg(0, 1, 0x60, 0xEC);
  gBS->Stall(20000);
  MmioWrite32(0x1042101CULL, 0x03);
  MmioWrite32(GPP1_CON, (MmioRead32(GPP1_CON) & ~0x00FF0000U) | 0x00220000U);
  MmioWrite32(GPP1_PUD, MmioRead32(GPP1_PUD) & ~0x00000F00U);

  Hsi2cReset();
  St = Hsi2cReadReg(0x52, Id, 3);
  L = AsciiSPrint(Buf, sizeof(Buf), "\r\n[TOUCH] St=%r ID=%02x %02x %02x\r\n", St, Id[0], Id[1], Id[2]);
  SerialPortWrite((UINT8*)Buf, L);
  gBS->Stall(2000000);

  Cmd = 0x10; Hsi2cWrite(&Cmd, 1, TRUE);
  Cmd = 0x61; Hsi2cWrite(&Cmd, 1, TRUE);

  if (EFI_ERROR(gBS->CreateEvent(EVT_NOTIFY_WAIT, TPL_NOTIFY, TouchWait, NULL, &mAbs.WaitForInput))) return EFI_DEVICE_ERROR;
  if (EFI_ERROR(gBS->InstallMultipleProtocolInterfaces(&H, &gEfiDevicePathProtocolGuid, &mDp, &gEfiAbsolutePointerProtocolGuid, &mAbs, NULL))) return EFI_DEVICE_ERROR;
  gBS->ConnectController(H, NULL, NULL, TRUE);
  if (!EFI_ERROR(gBS->CreateEvent(EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, PollTouch, NULL, &mTimer))) {
    gBS->SetTimer(mTimer, TimerPeriodic, 150000);
  }
  return EFI_SUCCESS;
}
