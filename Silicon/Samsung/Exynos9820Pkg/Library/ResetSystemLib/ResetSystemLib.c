#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/IoLib.h>
#include <Library/ResetSystemLib.h>

VOID EFIAPI ResetCold(VOID) { MmioOr32(0x15863A00ULL, 1U << 1); while (1) CpuPause(); }
VOID EFIAPI ResetWarm(VOID) { ResetCold(); }
VOID EFIAPI ResetShutdown(VOID) { MmioAnd32(0x1586030CULL, ~(1U << 8)); while (1) CpuPause(); }

VOID EFIAPI ResetPlatformSpecific(IN UINTN DataSize, IN VOID *ResetData) {
  CHAR16 *Str = (CHAR16 *)ResetData;
  if (Str != NULL && DataSize >= 14) {
    if (Str[0] == L'r' || Str[0] == L'R') MmioWrite32(0x15860810ULL, 0xFF);
    else if (Str[0] == L'b' || Str[0] == L'B' || Str[0] == L'f' || Str[0] == L'F') MmioWrite32(0x15860810ULL, 0xFC);
  }
  ResetCold();
}

VOID EFIAPI ResetSystem(IN EFI_RESET_TYPE T, IN EFI_STATUS S, IN UINTN D, IN VOID *R OPTIONAL) {
  if (T == EfiResetShutdown) ResetShutdown();
  else if (T == EfiResetPlatformSpecific) ResetPlatformSpecific(D, R);
  else ResetCold();
}
