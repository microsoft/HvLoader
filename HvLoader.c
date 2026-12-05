/** @file
  This is a shell application that loads a hypervisor loader binary, and 
  then calls into its entry point to load the hypervisor without running it.

  Copyright (c) Microsoft Corporation.
  Licensed under the MIT License.

**/

#include <stddef.h>
#include <Uefi.h>
#include <Library/PcdLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PeCoffLib.h>
#include <Library/PeCoffGetEntryPointLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/LoadFile.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/LoadPe32Image.h>
#include <IndustryStandard/PeImage.h>
#include <Guid/FileInfo.h>

#include "HvLoaderEfi.h"
#include "HvLoaderP.h"


//
// -------------------------------------------------------------------- Globals
//

EFI_GUID gEfiShimLockProtocolGuid = EFI_SHIM_LOCK_GUID;

//
// ------------------------------------------------------------------ Functions
//

/**
  Sleep for a given number of mSec.

  @param[in]  SleepMsec Number of mSec to sleep.

  @return EFI_SUCCESS   If execution was successfully delayed.
  @return Others
**/
EFI_STATUS 
Sleep (
  IN UINT32 SleepMsec
  )
{
	
  UINTN       Index;
  EFI_EVENT   Timer;
  EFI_STATUS  Status;

  Status = gBS->CreateEvent(EVT_TIMER, 0, NULL, NULL, &Timer);
  if (EFI_ERROR(Status)) {
    return Status;
  }

  Status = gBS->SetTimer(
                  Timer, 
                  TimerRelative, 
                  EFI_TIMER_PERIOD_MILLISECONDS(SleepMsec));

  if (EFI_ERROR(Status)) {
    goto Done;
  }

  Status = gBS->WaitForEvent(1, &Timer, &Index);

Done:

  gBS->CloseEvent(Timer);

  return Status;
}


/**
  Gets the hypervisor loader binary (DLL) file path from command line.
  The DLL path should be the first command line option!

  Note:
    This function uses "unsafe" string functions such as StrLen(), and 
    StrCmp(), since those are used with either constant strings, or strings
    created in the function, guaranteed to reside in accessible memory and
    are NULL terminated. If this changes in the future please consider using 
    the safe string functions such as StrnLenS(), and StrnCmp().


  @param[in]  LoadedImage     The EFI_LOADED_IMAGE_PROTOCOL interface for 
                              this app.
  @param[out] HvLoaderDllPath The return address of hypervisor loader
                              DLL path.
  @param[out] Flags           The return address of hypervisor loader
                              DLL path flags.

  @return EFI_SUCCESS         If DLL path was acquired successfully. 
  @return Others              Invalid args or out of resources. 
**/
EFI_STATUS
HvlGetHvLoaderDllPath (
  IN  EFI_LOADED_IMAGE_PROTOCOL *LoadedImage,
  OUT CHAR16*                   *HvLoaderDllPath,
  OUT UINT32                    *Flags
  )
{

  UINT32  MaxPathSize;
  CHAR16* Path;
  UINT32  PathSize;

  *Flags = 0;

  if ((LoadedImage == NULL) || (HvLoaderDllPath == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // If command line is empty, use the default path, otherwise use the first
  // command line option as the loader DLL path.
  //

  if (LoadedImage->LoadOptionsSize == 0) {
    Path = HVL_DEF_LOADER_DLL_PATH;
    PathSize = StrLen(Path);
  } else {
    MaxPathSize = LoadedImage->LoadOptionsSize / sizeof(CHAR16);
    Path = LoadedImage->LoadOptions;
    PathSize = 0;

    while (PathSize < MaxPathSize) {
      if (Path[PathSize] == (CHAR16)' ') {
        break;
      }

      PathSize++;
    } 
  }

  PathSize *= sizeof(CHAR16);

  *HvLoaderDllPath = AllocateZeroPool(PathSize + sizeof(CHAR16));
  if (*HvLoaderDllPath == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem(*HvLoaderDllPath, Path, PathSize);

  if (!StrCmp(*HvLoaderDllPath, HVL_DEF_LOADER_DLL_PATH)) {
    SET_FLAGS(*Flags, HVL_PATH_FLAG__DEF_PATH);
  } else if (!StrCmp(*HvLoaderDllPath, HVL_CMDLINE__TEST_RUN)) {
    SET_FLAGS(*Flags, HVL_PATH_FLAG__TEST_RUN);
  }

  return EFI_SUCCESS;
}


/**
  Get file size.

  @param[in]  FileHandle Handle of the opened file.
  @param[out] FileSize   Address of returned file size.

  @return EFI_SUCCESS    If file size was successfully acquired.
  @return Others
**/
EFI_STATUS
HvlGetFileSize (
  IN  EFI_FILE_HANDLE DllFileHandle,
  OUT UINTN           *DllFileSize
  )
{

  UINTN         BufferSize;
  EFI_FILE_INFO *DllFileInfo;
  EFI_STATUS    Status;

  DllFileInfo = NULL;

  BufferSize = 0;
  Status = DllFileHandle->GetInfo(
                            DllFileHandle, 
                            &gEfiFileInfoGuid, 
                            &BufferSize, 
                            NULL
                            );

  if (Status != EFI_BUFFER_TOO_SMALL) {
    Print(
      L"Error: Unexpected getting file information status %d, expected %s!\r\n", 
      Status,
      EFI_BUFFER_TOO_SMALL
      );

    goto Done;
  }

  DllFileInfo = AllocateZeroPool(BufferSize);
  if (DllFileInfo == NULL) {
    Print(
      L"Error: Failed to allocated %d bytes, for DLL file information!\r\n",
      BufferSize
      );

    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }

  Status = DllFileHandle->GetInfo(
                            DllFileHandle, 
                            &gEfiFileInfoGuid, 
                            &BufferSize, 
                            DllFileInfo
                            );

  if (EFI_ERROR(Status)) {
    Print(
      L"Error: Failed to get DLL file information, status %d!\r\n", 
      Status
      );

    goto Done;
  }

  *DllFileSize = DllFileInfo->FileSize;

  Status = EFI_SUCCESS;

Done:

  if (DllFileInfo != NULL) {
    FreePool(DllFileInfo);
  }

  return Status;
}


/**
  Checks the access permissions on a range of pages.

  @param[in]  MemoryAttr The firmware memory attribute interface.
  @param[in]  Base       Physical address of the first page.
  @param[in]  Length     Length of the range in bytes.
  @param[in]  Expected   Expected combination of RO, XP and RP attributes.

  @return EFI_SUCCESS             The permissions match throughout the range.
  @return EFI_SECURITY_VIOLATION  The reported permissions do not match.
  @return Others                  Firmware could not query the range.
**/
STATIC
EFI_STATUS
HvlCheckAttributes (
  IN EFI_MEMORY_ATTRIBUTE_PROTOCOL *MemoryAttr,
  IN EFI_PHYSICAL_ADDRESS          Base,
  IN UINTN                         Length,
  IN UINT64                        Expected
  )
{
  UINT64     Attributes;
  EFI_STATUS Status;

  Status = MemoryAttr->GetMemoryAttributes(
                         MemoryAttr,
                         Base,
                         Length,
                         &Attributes
                         );

  if (EFI_ERROR(Status)) {
    return Status;
  }

  Attributes &= EFI_MEMORY_RO | EFI_MEMORY_XP | EFI_MEMORY_RP;
  return (Attributes == Expected) ? EFI_SUCCESS : EFI_SECURITY_VIOLATION;
}


/**
  Makes the buffer non-executable before enabling writes.

  @param[in]  Buffer  The private page allocation to prepare for writing.

  @return EFI_SUCCESS  The buffer is readable, writable and non-executable.
  @return Others       The permissions could not be applied or verified.
**/
STATIC
EFI_STATUS
HvlMakeBufferWritable (
  IN HVL_IMAGE_BUFFER *Buffer
  )
{
  EFI_MEMORY_ATTRIBUTE_PROTOCOL *MemoryAttr;
  UINTN                         Length;
  EFI_STATUS                    Status;

  MemoryAttr = Buffer->MemoryAttr;
  Length = EFI_PAGES_TO_SIZE(Buffer->Pages);
  Status = MemoryAttr->SetMemoryAttributes(
                         MemoryAttr,
                         Buffer->Base,
                         Length,
                         EFI_MEMORY_XP
                         );

  if (EFI_ERROR(Status)) {
    return Status;
  }

  Status = MemoryAttr->ClearMemoryAttributes(
                         MemoryAttr,
                         Buffer->Base,
                         Length,
                         EFI_MEMORY_RO
                         );

  if (EFI_ERROR(Status)) {
    return Status;
  }

  return HvlCheckAttributes(MemoryAttr, Buffer->Base, Length, EFI_MEMORY_XP);
}


/**
  Clears private pages and restores their permissions before freeing them.

  @param[in,out]  Buffer  The allocation to release. Its page count is
                          cleared even if the pages cannot be recycled.

  @return EFI_SUCCESS  The pages were cleared, restored and freed.
  @return Others       The permissions could not be restored or the
                       allocation could not be released.
**/
STATIC
EFI_STATUS
HvlFreeImageBuffer (
  IN OUT HVL_IMAGE_BUFFER *Buffer
  )
{
  EFI_MEMORY_ATTRIBUTE_PROTOCOL *MemoryAttr;
  UINT64                        Length;
  EFI_STATUS                    Status;

  MemoryAttr = Buffer->MemoryAttr;
  Length = EFI_PAGES_TO_SIZE(Buffer->Pages);

  if (MemoryAttr == NULL) {
    ZeroMem((VOID *)(UINTN)Buffer->Base, Length);
    goto FreePages;
  }

  Status = HvlMakeBufferWritable(Buffer);
  if (!EFI_ERROR(Status)) {
    ZeroMem((VOID *)(UINTN)Buffer->Base, Length);
    if (CHECK_FLAG(Buffer->OriginalAttributes, EFI_MEMORY_RO)) {
      Status = MemoryAttr->SetMemoryAttributes(
                           MemoryAttr,
                           Buffer->Base,
                           Length,
                           EFI_MEMORY_RO
                           );
    }
  }

  if (!EFI_ERROR(Status) && !CHECK_FLAG(Buffer->OriginalAttributes, EFI_MEMORY_XP)) {
    Status = MemoryAttr->ClearMemoryAttributes(
                         MemoryAttr,
                         Buffer->Base,
                         Length,
                         EFI_MEMORY_XP
                         );
  }

  if (EFI_ERROR(Status)) {
    goto Done;
  }

FreePages:
  Status = gBS->FreePages(Buffer->Base, Buffer->Pages);

Done:
  if (EFI_ERROR(Status)) {
    Print(
      L"Error: Failed to release DLL pages at 0x%lx, status %r!\r\n",
      Buffer->Base,
      Status
      );
  }

  Buffer->Pages = 0;
  return Status;
}


/**
  Allocates zeroed pages for a file or image. When the protocol is available,
  the pages are made writable and non-executable.

  @param[in]  MemoryAttr The firmware memory attribute interface, if present.
  @param[in]  MemoryType EFI memory type to allocate.
  @param[in]  Size       Requested size in bytes.
  @param[in]  Alignment  Power-of-two alignment in bytes, at least one page.
  @param[out] Buffer     The allocation and its original page attributes.

  @return EFI_SUCCESS  The buffer is ready for writing.
  @return Others       Allocation or page protection failed.
**/
STATIC
EFI_STATUS
HvlAllocateImageBuffer (
  IN  EFI_MEMORY_ATTRIBUTE_PROTOCOL *MemoryAttr,
  IN  EFI_MEMORY_TYPE               MemoryType,
  IN  UINTN                         Size,
  IN  UINTN                         Alignment,
  OUT HVL_IMAGE_BUFFER              *Buffer
  )
{
  EFI_PHYSICAL_ADDRESS  Base;
  UINTN                 Pages;
  UINTN                 ExtraPages;
  UINTN                 PrefixPages;
  UINTN                 Length;
  EFI_STATUS            Status;

  //
  // Reserve enough pages to align the buffer within the allocation.
  //

  Pages = EFI_SIZE_TO_PAGES(Size);
  ExtraPages = EFI_SIZE_TO_PAGES(Alignment) - 1;
  Status = gBS->AllocatePages(
                  AllocateAnyPages,
                  MemoryType,
                  Pages + ExtraPages,
                  &Base
                  );

  if (EFI_ERROR(Status)) {
    return Status;
  }

  //
  // Locate the aligned buffer and count the pages before it.
  //

  Buffer->Base = ALIGN_VALUE(Base, Alignment);
  PrefixPages = EFI_SIZE_TO_PAGES(Buffer->Base - Base);
  Length = EFI_PAGES_TO_SIZE(Pages);

  //
  // Release leading pages and advance Base to the remaining allocation.
  //

  if (PrefixPages != 0) {
    Status = gBS->FreePages(Base, PrefixPages);
    if (EFI_ERROR(Status)) {
      goto FreeRawPages;
    }

    Base = Buffer->Base;
    ExtraPages -= PrefixPages;
  }

  //
  // Release any pages beyond the end of the buffer.
  //

  if (ExtraPages != 0) {
    Status = gBS->FreePages(Base + Length, ExtraPages);
    if (EFI_ERROR(Status)) {
      goto FreeRawPages;
    }

    ExtraPages = 0;
  }

  //
  // Keep the firmware's permissions if the protocol is unavailable.
  //

  Buffer->MemoryAttr = MemoryAttr;
  Buffer->Pages = Pages;
  if (MemoryAttr != NULL) {
    //
    // Save the original permissions so they can be restored on release.
    //

    Status = MemoryAttr->GetMemoryAttributes(
                           MemoryAttr,
                           Base,
                           Length,
                           &Buffer->OriginalAttributes
                           );

    if (EFI_ERROR(Status)) {
      goto FreeRawPages;
    }

    //
    // Do not repurpose pages that firmware has marked read-protected.
    //

    if (CHECK_FLAG(Buffer->OriginalAttributes, EFI_MEMORY_RP)) {
      Status = EFI_ACCESS_DENIED;
      goto FreeRawPages;
    }

    //
    // Once permissions may have changed, restore them before freeing pages.
    //

    Status = HvlMakeBufferWritable(Buffer);
    if (EFI_ERROR(Status)) {
      HvlFreeImageBuffer(Buffer);
      return Status;
    }
  }

  ZeroMem((VOID *)(UINTN)Base, Length);
  return EFI_SUCCESS;

FreeRawPages:
  //
  // Free only the pages still owned after trimming the allocation.
  //

  if (EFI_ERROR(gBS->FreePages(Base, Pages + ExtraPages))) {
    Print(L"Error: Failed to release unused DLL pages!\r\n");
  }

  Buffer->Pages = 0;
  return Status;
}


/**
  Reads HV loader dll file to memory.

  @param[in]  LoadedImage   The EFI_LOADED_IMAGE_PROTOCOL interface for 
                            this app.
  @param[in]  MemoryAttr    The firmware memory attribute interface, if present.
  @param[in]  DllFilePath   The hypervisor loader DLL file path.
  @param[out] DllFileBuffer Address of returned HV loader DLL buffer.
  @param[out] DllFileSize   Address of returned HV loader DLL buffer size.

  @return EFI_SUCCESS       If DLL file was successfully read to memory buffer.
  @return Others            If DLL file was not found, or we ran out of 
                            resources.
**/
EFI_STATUS
HvlLoadLoaderDll (
  IN  EFI_LOADED_IMAGE_PROTOCOL     *LoadedImage,
  IN  EFI_MEMORY_ATTRIBUTE_PROTOCOL *MemoryAttr,
  IN  CHAR16                        *DllFilePath,
  OUT HVL_IMAGE_BUFFER              *DllFileBuffer,
  OUT UINTN                         *DllFileSize
  )
{

  EFI_FILE_HANDLE                 DllFileHandle;
  EFI_FILE_HANDLE                 FsRoot;
  EFI_STATUS                      Status;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Vol;
  UINTN                           ReadSize;

  DllFileHandle = NULL;
  FsRoot = NULL;

  //
  // Get the volume where hvloader.efi resides.
  //

  Status = gBS->HandleProtocol(
                  LoadedImage->DeviceHandle,
                  &gEfiSimpleFileSystemProtocolGuid,
                  (VOID **)&Vol
                  );

  if (EFI_ERROR(Status)) {
    Print(
      L"Error: Opening EfiSimpleFileSystemProtocolGuid failed, "
      L"status 0x%X!\r\n", 
      Status
      );

    goto Done;
  }

  //
  // Get volume root.
  //

  Status = Vol->OpenVolume(Vol, &FsRoot);
  if (EFI_ERROR(Status)) {
    Print(L"Error: Opening FS root failed, status %d!\r\n", Status);
    goto Done;
  }

  //
  // Open the loader DLL file. Path is relative to efi partition.
  //

  Status = FsRoot->Open(
                    FsRoot, 
                    &DllFileHandle, 
                    DllFilePath, 
                    EFI_FILE_MODE_READ, 
                    EFI_FILE_READ_ONLY
                    );

  if (EFI_ERROR(Status)) {
    Print(
      L"Error: Failed to open DLL file %s, status %d!\r\n", 
      DllFilePath, 
      Status
      );

    goto Done;
  }

  //
  // Get DLL file size information.
  //

  Status = HvlGetFileSize(DllFileHandle, DllFileSize);
  if (EFI_ERROR(Status)) {
    Print(
      L"Error: Failed to get DLL file information, status %d!\r\n", 
      Status
      );

    goto Done;
  }

  //
  // Allocate a buffer and read the DLL file to memory.
  //

  if ((*DllFileSize == 0) || (*DllFileSize > MAX_UINT32)) {
    Status = EFI_BAD_BUFFER_SIZE;
    goto Done;
  }

  Status = HvlAllocateImageBuffer(
             MemoryAttr,
             EfiLoaderData,
             *DllFileSize,
             EFI_PAGE_SIZE,
             DllFileBuffer
             );

  if (EFI_ERROR(Status)) {
    goto Done;
  }

  ReadSize = *DllFileSize;
  Status = DllFileHandle->Read(
                            DllFileHandle,
                            &ReadSize,
                            (VOID *)(UINTN)DllFileBuffer->Base
                            );

  if (!EFI_ERROR(Status) && (ReadSize != *DllFileSize)) {
    Status = EFI_LOAD_ERROR;
  }
  if (EFI_ERROR(Status)) {
    Print(
      L"Error: Failed to read DLL file, status %d size %d!\r\n", 
      Status, 
      ReadSize
      );

    goto Done;
  }

  Status = EFI_SUCCESS;

Done:

  if (EFI_ERROR(Status) && (DllFileBuffer->Pages != 0)) {
    HvlFreeImageBuffer(DllFileBuffer);
  }

  if (DllFileHandle != NULL) {
    DllFileHandle->Close(DllFileHandle);
  }

  if(FsRoot != NULL) {
    FsRoot->Close(FsRoot);
  }

  return Status;
}


/**
  Use EFI_SHIM_LOCK_GUID_PROTOCOL to verify a memory buffer.
  This call verifies the content is correctly signed and extends the TPM PCRs 
  with the content hash.

  In case of a binary file, input buffer should contain the file as read from 
  disk, before any processing is applied, like image relocations, etc.

  @param[in]  Contet      File content to be verified.
  @param[in]  ContetSize  File content size (bytes).

  @return EFI_SUCCESS     File content is verified, and TPM PCRs are extended
                          file's hash.
  @return Others          Otherwise.
**/
EFI_STATUS
HvlShimVerify (
  IN  VOID    *Contet,
  IN  UINT32  ContetSize
  )
{

  EFI_SHIM_LOCK_GUID_PROTOCOL *ShimLock;
  EFI_STATUS                  Status;

  Status = gBS->LocateProtocol(
                  &gEfiShimLockProtocolGuid,
                  NULL,
                  (VOID **)&ShimLock
                  );

  if (EFI_ERROR(Status)) {
    Print(
      L"Error: Failed to locate SHIM_LOCK protocol, status %d!\r\n",
      Status
      );

    return Status;
  }

  Status = ShimLock->Verify(Contet, ContetSize);
  if (EFI_ERROR(Status)) {
    Print(L"Error: SHIM_LOCK verification failed, status %d!\r\n", Status);
    return Status;
  }

  return EFI_SUCCESS;
}


/**
  Reads a range of bytes from the in-memory PE/COFF file.

  @param[in]     Handle  The HVL_IMAGE_FILE supplied to the PE/COFF loader.
  @param[in]     Offset  Byte offset from the start of the file.
  @param[in,out] Size    Bytes requested on entry and bytes copied on return.
  @param[out]    Buffer  Destination for the requested bytes.

  @return RETURN_SUCCESS     The requested bytes were copied.
  @return RETURN_LOAD_ERROR  The range extends beyond the file; no bytes
                             were copied.
**/
STATIC
RETURN_STATUS
EFIAPI
HvlReadImage (
  IN     VOID  *Handle,
  IN     UINTN Offset,
  IN OUT UINTN *Size,
  OUT    VOID  *Buffer
  )
{
  HVL_IMAGE_FILE *File;

  File = Handle;
  if ((Offset > File->Size) || (*Size > File->Size - Offset)) {
    *Size = 0;
    return RETURN_LOAD_ERROR;
  }

  CopyMem(Buffer, (UINT8 *)File->Data + Offset, *Size);
  return RETURN_SUCCESS;
}


/**
  Gets the size of a PE/COFF section in memory.

  @param[in]  Section  The PE/COFF section header.

  @return The virtual size in bytes, or the raw data size if the virtual
          size is zero.
**/
STATIC
UINTN
HvlSectionSize (
  IN EFI_IMAGE_SECTION_HEADER *Section
  )
{
  return (Section->Misc.VirtualSize != 0) ? Section->Misc.VirtualSize : Section->SizeOfRawData;
}


/**
  Validates the signed image layout before loading or relocating any section.

  @param[in]  Context      Image information from the PE/COFF loader.
  @param[in]  File         The verified PE/COFF file and its size.
  @param[out] Sections     Section table in the file, valid on success.
  @param[out] SectionCount Number of entries in the section table.
  @param[out] EntryRva     Entry point relative to the image base.

  @return EFI_SUCCESS             The layout permits per-page protection.
  @return EFI_UNSUPPORTED         The format, NX flag or alignment is unsupported.
  @return EFI_LOAD_ERROR          The headers or section ranges are invalid.
  @return EFI_SECURITY_VIOLATION  A section is writable and executable, or
                                  the entry point is not in executable code.
**/
STATIC
EFI_STATUS
HvlValidateImageLayout (
  IN  PE_COFF_LOADER_IMAGE_CONTEXT *Context,
  IN  HVL_IMAGE_FILE               *File,
  OUT EFI_IMAGE_SECTION_HEADER     **Sections,
  OUT UINTN                        *SectionCount,
  OUT UINTN                        *EntryRva
  )
{
  EFI_IMAGE_NT_HEADERS64   *Header;
  EFI_IMAGE_SECTION_HEADER *Section;
  UINTN                    Offset;
  UINTN                    Index;
  UINTN                    End;
  UINTN                    Size;
  UINTN                    Rva;
  BOOLEAN                  EntryIsCode;

  Offset = Context->PeCoffHeaderOffset;
  if ((Context->SizeOfHeaders > File->Size) || (Offset > Context->SizeOfHeaders) ||
      (OFFSET_OF(EFI_IMAGE_NT_HEADERS64, OptionalHeader.DataDirectory) >
       Context->SizeOfHeaders - Offset)) {
    return EFI_LOAD_ERROR;
  }

  Header = (EFI_IMAGE_NT_HEADERS64 *)((UINT8 *)File->Data + Offset);
  if ((Header->Signature != EFI_IMAGE_NT_SIGNATURE) ||
      !EFI_IMAGE_MACHINE_TYPE_SUPPORTED(Header->FileHeader.Machine) ||
      (Header->OptionalHeader.Magic != EFI_IMAGE_NT_OPTIONAL_HDR64_MAGIC) ||
      !CHECK_FLAG(Header->OptionalHeader.DllCharacteristics, IMAGE_DLLCHARACTERISTICS_NX_COMPAT) ||
      (Context->SectionAlignment < EFI_PAGE_SIZE) ||
      ((Context->SectionAlignment & (Context->SectionAlignment - 1)) != 0)) {
    return EFI_UNSUPPORTED;
  }

  Offset += OFFSET_OF(EFI_IMAGE_NT_HEADERS64, OptionalHeader);
  Offset += Header->FileHeader.SizeOfOptionalHeader;
  *SectionCount = Header->FileHeader.NumberOfSections;
  if ((Offset > Context->SizeOfHeaders) ||
      (*SectionCount > (Context->SizeOfHeaders - Offset) / sizeof(*Section))) {
    return EFI_LOAD_ERROR;
  }

  *Sections = (EFI_IMAGE_SECTION_HEADER *)((UINT8 *)File->Data + Offset);
  *EntryRva = Header->OptionalHeader.AddressOfEntryPoint;
  EntryIsCode = FALSE;
  End = ALIGN_VALUE(Context->SizeOfHeaders, EFI_PAGE_SIZE);

  for (Index = 0; Index < *SectionCount; Index++) {
    Section = &(*Sections)[Index];
    Rva = Section->VirtualAddress;
    Size = HvlSectionSize(Section);

    if (((Rva & (Context->SectionAlignment - 1)) != 0) ||
        (Rva < End) || (Rva > Header->OptionalHeader.SizeOfImage) ||
        (Size > Header->OptionalHeader.SizeOfImage - Rva)) {
      return EFI_LOAD_ERROR;
    }

    if (CHECK_FLAG(Section->Characteristics, EFI_IMAGE_SCN_MEM_EXECUTE)) {
      if (CHECK_FLAG(Section->Characteristics, EFI_IMAGE_SCN_MEM_WRITE)) {
        return EFI_SECURITY_VIOLATION;
      }
      if ((*EntryRva >= Rva) && (*EntryRva - Rva < Size)) {
        EntryIsCode = TRUE;
      }
    }

    End = ALIGN_VALUE(Rva + Size, EFI_PAGE_SIZE);
  }

  return EntryIsCode ? EFI_SUCCESS : EFI_SECURITY_VIOLATION;
}


/**
  Applies and verifies the signed image's section permissions. Headers,
  gaps and read-only data remain read-only and non-executable.

  @param[in]  Buffer       The relocated image in writable, non-executable pages.
  @param[in]  Sections     The validated section table in the signed file.
  @param[in]  SectionCount Number of entries in the section table.

  @return EFI_SUCCESS  The final page permissions were applied and verified.
  @return Others       The image must not be executed because applying or
                       verifying its permissions failed.
**/
STATIC
EFI_STATUS
HvlProtectImage (
  IN HVL_IMAGE_BUFFER         *Buffer,
  IN EFI_IMAGE_SECTION_HEADER *Sections,
  IN UINTN                    SectionCount
  )
{
  EFI_MEMORY_ATTRIBUTE_PROTOCOL *MemoryAttr;
  EFI_IMAGE_SECTION_HEADER      *Section;
  EFI_PHYSICAL_ADDRESS          Base;
  UINT64                        Attribute;
  UINT64                        Expected;
  UINTN                         Index;
  UINTN                         Length;
  EFI_STATUS                    Status;

  MemoryAttr = Buffer->MemoryAttr;
  Length = EFI_PAGES_TO_SIZE(Buffer->Pages);
  Status = MemoryAttr->SetMemoryAttributes(
                       MemoryAttr,
                       Buffer->Base,
                       Length,
                       EFI_MEMORY_RO
                       );

  if (EFI_ERROR(Status)) {
    return Status;
  }

  Status = HvlCheckAttributes(
             MemoryAttr,
             Buffer->Base,
             Length,
             EFI_MEMORY_RO | EFI_MEMORY_XP
             );

  if (EFI_ERROR(Status)) {
    return Status;
  }

  for (Index = 0; Index < SectionCount; Index++) {
    Section = &Sections[Index];
    Length = ALIGN_VALUE(HvlSectionSize(Section), EFI_PAGE_SIZE);
    if (Length == 0) {
      continue;
    }

    if (CHECK_FLAG(Section->Characteristics, EFI_IMAGE_SCN_MEM_EXECUTE)) {
      Attribute = EFI_MEMORY_XP;
      Expected = EFI_MEMORY_RO;
    } else if (CHECK_FLAG(Section->Characteristics, EFI_IMAGE_SCN_MEM_WRITE)) {
      Attribute = EFI_MEMORY_RO;
      Expected = EFI_MEMORY_XP;
    } else {
      continue;
    }

    Base = Buffer->Base + Section->VirtualAddress;
    Status = MemoryAttr->ClearMemoryAttributes(
                           MemoryAttr,
                           Base,
                           Length,
                           Attribute
                           );

    if (EFI_ERROR(Status)) {
      return Status;
    }

    Status = HvlCheckAttributes(MemoryAttr, Base, Length, Expected);

    if (EFI_ERROR(Status)) {
      return Status;
    }
  }

  return EFI_SUCCESS;
}


/**
  Loads, relocates and protects a PE/COFF image.

  @param[in]  MemoryAttr      The firmware memory attribute interface, if present.
  @param[in]  File            The verified PE/COFF file and its size.
  @param[out] ImageBuffer     Private image allocation for failure cleanup.
  @param[out] LoadedImageInfo The loaded image information.

  @return EFI_SUCCESS         The image is loaded, relocated and, if the
                              protocol is available, protected.
  @return Others              Image validation, loading, relocation or page
                              protection failed.
**/
EFI_STATUS
HvlLoadPeCoffImage (
  IN  EFI_MEMORY_ATTRIBUTE_PROTOCOL *MemoryAttr,
  IN  HVL_IMAGE_FILE                *File,
  OUT HVL_IMAGE_BUFFER              *ImageBuffer,
  OUT HVL_LOADED_IMAGE_INFO         *LoadedImageInfo
  )
{

  PE_COFF_LOADER_IMAGE_CONTEXT  ImageContext;
  EFI_IMAGE_SECTION_HEADER      *Sections;
  UINTN                         SectionCount;
  UINTN                         EntryRva;
  EFI_STATUS                    Status;

  ZeroMem(&ImageContext, sizeof(ImageContext));
  ImageContext.Handle    = File;
  ImageContext.ImageRead = HvlReadImage;

  Status = PeCoffLoaderGetImageInfo(&ImageContext);
  if (EFI_ERROR (Status)) {
    Print(L"Error: PeCoffLoaderGetImageInfo failed, status %d!\r\n", Status);
    goto Done;
  }

  //
  // Allocate Memory for the image.
  // We use memory type of HVL_IMAGE_MEMORY_TYPE, and save it in the loaded
  // image information. HV loader DLL can mark these pages as 
  // EfiConventionalMemory so the guest kernel can reclaim those.
  //

  Status = HvlValidateImageLayout(
             &ImageContext,
             File,
             &Sections,
             &SectionCount,
             &EntryRva
             );

  if (EFI_ERROR(Status)) {
    Print(
      L"Error: DLL does not have a supported protected image layout, "
      L"status %r!\r\n",
      Status
      );

    goto Done;
  }

  Status = HvlAllocateImageBuffer(
             MemoryAttr,
             HVL_IMAGE_MEMORY_TYPE,
             ImageContext.ImageSize,
             ImageContext.SectionAlignment,
             ImageBuffer
             );

  if (EFI_ERROR (Status)) {
    Print(
      L"Error: Could not allocate image pages, status %r!\r\n",
      Status
      );

    goto Done;
  }

  ImageContext.ImageAddress = ImageBuffer->Base;

  //
  // Load the image to our new buffer.
  //

  Status = PeCoffLoaderLoadImage(&ImageContext);
  if (EFI_ERROR (Status)) {
    Print(L"Error: PeCoffLoaderLoadImage failed, status %d!\r\n", Status);
    goto Done;
  }

  //
  // Relocate the image in our new buffer.
  //

  Status = PeCoffLoaderRelocateImage(&ImageContext);
  if (EFI_ERROR (Status)) {
    Print(L"Error: PeCoffLoaderRelocateImage failed, status %d!\r\n", Status);
    goto Done;
  }

  if (ImageContext.EntryPoint != ImageBuffer->Base + EntryRva) {
    Status = EFI_SECURITY_VIOLATION;
    goto Done;
  }

  //
  // Make relocated instructions visible before handing off to the payload.
  //

  InvalidateInstructionCacheRange(
    (VOID *)(UINTN)ImageBuffer->Base,
    (UINTN)ImageContext.ImageSize
    );

  //
  // Apply and verify the final section permissions after relocation.
  //

  if (MemoryAttr != NULL) {
    Status = HvlProtectImage(ImageBuffer, Sections, SectionCount);
    if (EFI_ERROR(Status)) {
      Print(L"Error: Failed to protect DLL sections, status %r!\r\n", Status);
      goto Done;
    }
  }

  LoadedImageInfo->Version          = HVL_VERSION;
  LoadedImageInfo->Size             = sizeof(*LoadedImageInfo);
  LoadedImageInfo->Flags            = HVL_FLAG_ENV_EFI;
  LoadedImageInfo->ImageAddress     = ImageContext.ImageAddress;
  LoadedImageInfo->ImageSize        = ImageContext.ImageSize;
  LoadedImageInfo->ImagePages       = ImageBuffer->Pages;
  LoadedImageInfo->ImageMemoryType  = HVL_IMAGE_MEMORY_TYPE;
  LoadedImageInfo->EntryPoint       = ImageContext.EntryPoint;

  Status = EFI_SUCCESS;

Done:

  return Status;
}


/**
  HvLoader.efi application entry point.

  HvLoader.efi securely loads an external hypervisor loader, and calls its 
  entrypoint.
  The external loader entrypoint is assumed to be of 
  HV_LOADER_IMAGE_ENTRY_POINT type, and HvLoader.efi passes it's own 
  ImageHandle, so the loader has access to HvLoder.efi's command line options, 
  provided by the boot loader.

  @param[in] ImageHandle    The firmware allocated handle for the EFI image.
  @param[in] SystemTable    A pointer to the EFI System Table.

  @retval EFI_SUCCESS       The entry point is executed successfully.
  @retval other             Some error occurs when executing this entry point.

**/
EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  CHAR16                        *DllFilePath;
  HVL_IMAGE_BUFFER              DllFileBuffer = { 0 };
  HVL_IMAGE_BUFFER              ImageBuffer = { 0 };
  HVL_IMAGE_FILE                File;
  EFI_MEMORY_ATTRIBUTE_PROTOCOL *MemoryAttr;
  UINT32                        DllPathFlags;
  HVL_LOADED_IMAGE_INFO         DllImageInfo;
  EFI_LOADED_IMAGE_PROTOCOL     *LoadedImage;
  EFI_STATUS                    Status;

  Print(L"Hvloader.efi starting...\r\n");
  
  DllFilePath         = NULL;
  DllPathFlags        = 0;
  ZeroMem(&DllImageInfo, sizeof(DllImageInfo));

  //
  // Get access to loader app command line, device path, etc.
  //

  Status = gBS->HandleProtocol(
                  ImageHandle,
                  &gEfiLoadedImageProtocolGuid,
                  (VOID **)&LoadedImage
                  );

  if (EFI_ERROR(Status)) {
    Print(
      L"Error: Failed to access loader app information, status %d!\r\n",
      Status
      );

    goto Done;
  }

  //
  // Get HV loader DLL path.
  //

  Status = HvlGetHvLoaderDllPath(LoadedImage, &DllFilePath, &DllPathFlags);
  if (EFI_ERROR(Status)) {
    Print(L"Error: Failed to get DLL path, status %d!\r\n", Status);
    goto Done;
  }    

#if HVL_TEST
  if (CHECK_FLAG(DllPathFlags, HVL_PATH_FLAG__TEST_RUN)) {
    HvlTestRun();
    goto Done;
  }
#endif // HVL_TEST

  //
  // Read HV loader DLL file to memory.
  //

  Status = gBS->LocateProtocol(
                  &gEfiMemoryAttributeProtocolGuid,
                  NULL,
                  (VOID **)&MemoryAttr
                  );

  if (Status == EFI_NOT_FOUND) {
    MemoryAttr = NULL;
    Print(
      L"Warning: EFI Memory Attribute Protocol not found. "
      L"Continuing with firmware page permissions.\r\n"
      );

  } else if (EFI_ERROR(Status)) {
    Print(
      L"Error: EFI Memory Attribute Protocol lookup failed, status %r!\r\n",
      Status
      );

    goto Done;
  }

  Status = HvlLoadLoaderDll(
              LoadedImage, 
              MemoryAttr,
              DllFilePath, 
              &DllFileBuffer, 
              &File.Size
              );

  //
  // If the given DLL file was not found, try the default path.
  //

  if ((Status == EFI_NOT_FOUND) &&
      (!CHECK_FLAG(DllPathFlags, HVL_PATH_FLAG__DEF_PATH))) {

        Status = HvlLoadLoaderDll(
                    LoadedImage, 
                    MemoryAttr,
                    HVL_DEF_LOADER_DLL_PATH, 
                    &DllFileBuffer, 
                    &File.Size
                    );
  }

  if (EFI_ERROR(Status)) {
    Print(L"Error: Failed to load DLL file to memory, status %d!\r\n", Status);
    goto Done;
  }    

  //
  // Verify the file is correctly signed, and extend the TPM PCRs with 
  // file's hash.
  //

  File.Data = (VOID *)(UINTN)DllFileBuffer.Base;
  Status = HvlShimVerify(File.Data, (UINT32)File.Size);
  if (EFI_ERROR(Status)) {
    Print(L"Error: DLL file verification failed, status %d!\r\n", Status);
    goto Done;
  }    

  //
  // Load HV loader DLL (PE/COFF) image from buffer.
  //

  Status = HvlLoadPeCoffImage(MemoryAttr, &File, &ImageBuffer, &DllImageInfo);
  if (EFI_ERROR(Status)) {
    Print(L"Error: Failed to load PE/COFF image, status %d!\r\n", Status);
    goto Done;
  }

  Status = HvlFreeImageBuffer(&DllFileBuffer);
  if (EFI_ERROR(Status)) {
    goto Done;
  }

  //
  // Call the hypervisor loader entrypoint to load the hypervisor
  // and register the hypervisor protocol to be used by the guest kernel.
  //

  Status = ((HV_LOADER_IMAGE_ENTRY_POINT)DllImageInfo.EntryPoint)(
                                            ImageHandle, 
                                            SystemTable,
                                            &DllImageInfo
                                            );

  if (EFI_ERROR(Status)) {
    if (Status == EFI_SECURITY_VIOLATION) {
      Print(L"Error: Hypervisor failed security verification!\r\n");
    } else {
      Print(L"Error: HV loader failed, status %d!\r\n", Status);
    }
    goto Done;
  }

  Status = EFI_SUCCESS;

Done:

  //
  // Failure cleanup
  //

  if (Status != EFI_SUCCESS) {

    //
    // Allow time to read error message.
    //

    Sleep(HVL_ERROR_MESSAGE_DELAY_MS);

    if (ImageBuffer.Pages != 0) {
      HvlFreeImageBuffer(&ImageBuffer);
    }
  }

  //
  // General cleanup
  //

  if (DllFilePath != NULL) {
    FreePool(DllFilePath);
  }

  if (DllFileBuffer.Pages != 0) {
    HvlFreeImageBuffer(&DllFileBuffer);
  }
  
  return Status;
}