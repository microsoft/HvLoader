/** @file
  Definitions used by privately by HvLoader.efi application.

  Copyright (c) Microsoft Corporation.
  Licensed under the MIT License.

**/

#ifndef __HVLOADERP_H__
#define __HVLOADERP_H__

#include <Protocol/MemoryAttribute.h>

//
// -------------------------------------------------------------------- Defines
//

//
// HVL_TEST build. 
// Set to 1 to enable and use '--Test' command line option, for example:
// menuentry "With Hypervisor" {
//  ...
//  chainloader /HvLoader.efi --Test
//  boot
//  ...
// }
// 
//
#define HVL_TEST          0
#define HVL_TEST_VERBOSE  0

//
// Delay in mSec for displaying a fatal error message.
//
#define HVL_ERROR_MESSAGE_DELAY_MS  3000

//
// Default HV loader DLL path.
//
#define HVL_DEF_LOADER_DLL_PATH   L"\\lxhvloader.dll"

//
// Default HV loader DLL path.
//
#define HVL_CMDLINE__TEST_RUN     L"--Test"

//
// Useful macros for setting and checking flags.
//
#define SET_FLAGS(_x, _f)         ((_x) |= (_f))
#define CLEAR_FLAGS(_x, _f)       ((_x) &= ~(_f))
#define CHECK_FLAG(_x, _f)        ((_x) & (_f))

//
// HV loader DLL path flags.
//
#define HVL_PATH_FLAG__DEF_PATH   0x00000001
#define HVL_PATH_FLAG__TEST_RUN   0x80000000

//
// The type of memory used for the hypervisor loader image.
// This memory can be reclaimed by the guest kernel, after the hypervisor has 
// started.
//
#define HVL_IMAGE_MEMORY_TYPE     EfiLoaderCode

//
// SHIM LOCK protocol GUID.
//
#define EFI_SHIM_LOCK_GUID \
        {0x605dab50, 0xe046, 0x4300, \
        {0xab, 0xb6, 0x3d, 0xd8, 0x10, 0xdd, 0x8b, 0x23 }}


//
// ---------------------------------------------------------------------- Types
//

//
// EFI_SHIM_LOCK_GUID_PROTOCOL
//

/**
  This is the EFI_SHIM_LOCK_GUID_PROTOCOL content verify method..

  @param[in]  Buffer    The memory buffer containing the data to be verified. 
  @param[in]  Size      Size of data to be verified.

  @return EFI_SUCCESS   File content is verified, and TPM PCRs are extended
                        file's hash.
  @return Others        Otherwise.
**/
typedef
EFI_STATUS
(*EFI_SHIM_LOCK_VERIFY) (
    IN VOID    *Buffer,
    IN UINT32  Size
    );

//
// EFI_SHIM_LOCK_GUID_PROTOCOL protocol interface
//
typedef struct  {
    EFI_SHIM_LOCK_VERIFY  Verify;
    VOID                  *Hash;
    VOID                  *Context;
} EFI_SHIM_LOCK_GUID_PROTOCOL;

//
// Private page allocation and permissions to restore before freeing it.
//
typedef struct {
  EFI_MEMORY_ATTRIBUTE_PROTOCOL *MemoryAttr;
  EFI_PHYSICAL_ADDRESS          Base;
  UINTN                         Pages;
  UINT64                        OriginalAttributes;
} HVL_IMAGE_BUFFER;

//
// File contents and byte length used by the PE/COFF image reader.
//
typedef struct {
  VOID  *Data;
  UINTN Size;
} HVL_IMAGE_FILE;


//
// -------------------------------------------------------------------- Globals
//

extern EFI_GUID gEfiShimLockProtocolGuid;


//
// ------------------------------------------------------------------ FUnctions
//

VOID
HvlTestRun (
  VOID
  );

#endif // !__HVLOADERP_H__