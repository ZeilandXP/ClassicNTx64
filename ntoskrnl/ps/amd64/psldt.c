/*
 * PROJECT:     NTKRNL64 (ReactOS kernel, amd64)
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     LDT services for amd64: NtSetLdtEntries and the
 *              ProcessLdtInformation / ProcessLdtSize information classes
 *
 * Only user code and data descriptors are accepted: no system descriptors,
 * no gates (so call gates never need emulating in long mode), no conforming
 * code, DPL must be 3 and the 64-bit (L) bit must be clear. Pages above the
 * user address space are supervisor-only, so a segment that reaches past it
 * still cannot touch kernel memory.
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

/* Serialises all LDT changes. Push locks are valid when zero-initialised. */
static EX_PUSH_LOCK PspLdtLock;

/* Descriptor type field (5 bits: S | type) */
#define LDT_TYPE_S              0x10    /* code/data, not system */
#define LDT_TYPE_CODE           0x08
#define LDT_TYPE_CONFORM_EXPDN  0x04    /* conforming (code) / expand-down (data) */

/* PRIVATE FUNCTIONS *********************************************************/

static
VOID
PspLockLdt(VOID)
{
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&PspLdtLock);
}

static
VOID
PspUnlockLdt(VOID)
{
    ExReleasePushLockExclusive(&PspLdtLock);
    KeLeaveCriticalRegion();
}

BOOLEAN
NTAPI
PspIsLdtDescriptorValid(
    _In_ PLDT_ENTRY Entry)
{
    ULONG Type = Entry->HighWord.Bits.Type;
    ULONG Base, Limit;

    /* An all-zero type/DPL descriptor marks a free slot */
    if ((Type == 0) && (Entry->HighWord.Bits.Dpl == 0))
        return TRUE;

    /* Code or data only, user privilege, never 64-bit code */
    if (!(Type & LDT_TYPE_S)) return FALSE;
    if ((Type & LDT_TYPE_CODE) && (Type & LDT_TYPE_CONFORM_EXPDN)) return FALSE;
    if (Entry->HighWord.Bits.Dpl != 3) return FALSE;
    if (Entry->HighWord.Bits.Reserved_0) return FALSE;    /* L bit */

    /* Not-present descriptors are inert until made present */
    if (!Entry->HighWord.Bits.Pres) return TRUE;

    Base = Entry->BaseLow |
           ((ULONG)Entry->HighWord.Bytes.BaseMid << 16) |
           ((ULONG)Entry->HighWord.Bytes.BaseHi << 24);
    Limit = Entry->LimitLow | ((ULONG)Entry->HighWord.Bits.LimitHi << 16);

    if (Type & LDT_TYPE_CONFORM_EXPDN)
        Limit = Entry->HighWord.Bits.Default_Big ? 0xFFFFFFFF : 0xFFFF;
    else if (Entry->HighWord.Bits.Granularity)
        Limit = (Limit << 12) | 0xFFF;

    /*
     * NT rejects segments reaching into kernel space. Some DOS extenders
     * build wrapping selectors; like ReactOS i386 we allow them, because
     * page protection still blocks the access.
     */
    if (((ULONG64)Base + Limit) > (ULONG_PTR)MmHighestUserAddress)
    {
        DPRINT1("LDT descriptor %08lx+%08lx reaches past user space\n", Base, Limit);
    }

    return TRUE;
}

/*
 * Resize (when NewSize != current) and update an LDT range.
 * Entries may be NULL to only resize. Caller holds the LDT lock.
 */
static
NTSTATUS
PspUpdateLdt(
    _In_ PEPROCESS Process,
    _In_ ULONG NewSize,
    _In_ ULONG Offset,
    _In_ ULONG Length,
    _In_reads_bytes_opt_(Length) PLDT_ENTRY Entries)
{
    PKI_LDT OldLdt, NewLdt;
    ULONG OldSize;

    ASSERT((NewSize % sizeof(LDT_ENTRY)) == 0);
    ASSERT(NewSize <= KI_LDT_MAX_SIZE);
    ASSERT((Entries == NULL) || (Offset + Length <= NewSize));

    OldLdt = (PKI_LDT)Process->LdtInformation;
    OldSize = OldLdt ? OldLdt->Size : 0;

    if (NewSize == OldSize)
    {
        /*
         * Same size: update in place. Each descriptor is one aligned
         * 64-bit store, so a processor loading a selector concurrently
         * sees either the old or the new descriptor.
         */
        if (Entries && Length)
        {
            ULONG i;
            for (i = 0; i < Length / sizeof(LDT_ENTRY); i++)
            {
                InterlockedExchange64((PLONG64)&OldLdt->Entries[Offset / sizeof(LDT_ENTRY) + i],
                                      *(PLONG64)&Entries[i]);
            }
        }
        return STATUS_SUCCESS;
    }

    if (NewSize == 0)
    {
        NewLdt = NULL;
    }
    else
    {
        NewLdt = ExAllocatePoolZero(NonPagedPool,
                                    FIELD_OFFSET(KI_LDT, Entries) + NewSize,
                                    TAG_LDT);
        if (!NewLdt) return STATUS_INSUFFICIENT_RESOURCES;

        NewLdt->Size = NewSize;
        if (OldLdt)
        {
            RtlCopyMemory(NewLdt->Entries, OldLdt->Entries, min(OldSize, NewSize));
        }
        if (Entries && Length)
        {
            RtlCopyMemory((PUCHAR)NewLdt->Entries + Offset, Entries, Length);
        }
    }

    /* Publish and reload on every processor running this process */
    KeSetProcessLdt(&Process->Pcb, NewLdt);

    if (OldLdt) ExFreePoolWithTag(OldLdt, TAG_LDT);
    return STATUS_SUCCESS;
}

static
NTSTATUS
PspSetLdtEntriesLocked(
    _In_ PEPROCESS Process,
    _In_ ULONG Offset,
    _In_ ULONG Length,
    _In_reads_bytes_(Length) PLDT_ENTRY Entries)
{
    PKI_LDT Ldt = (PKI_LDT)Process->LdtInformation;
    ULONG CurrentSize = Ldt ? Ldt->Size : 0;
    ULONG i;

    for (i = 0; i < Length / sizeof(LDT_ENTRY); i++)
    {
        if (!PspIsLdtDescriptorValid(&Entries[i]))
            return STATUS_INVALID_LDT_DESCRIPTOR;
    }

    /* The LDT only ever grows to cover the highest written selector */
    return PspUpdateLdt(Process,
                        max(CurrentSize, Offset + Length),
                        Offset,
                        Length,
                        Entries);
}

/* PUBLIC FUNCTIONS **********************************************************/

VOID
NTAPI
PspDeleteLdt(
    _In_ PEPROCESS Process)
{
    PKI_LDT Ldt = (PKI_LDT)Process->LdtInformation;

    /* The process has no threads left, so no processor can be using it */
    if (Ldt)
    {
        Process->LdtInformation = NULL;
        ExFreePoolWithTag(Ldt, TAG_LDT);
    }
}

VOID
NTAPI
PspDeleteVdmObjects(
    _In_ PEPROCESS Process)
{
    if (Process->VdmObjects == NULL)
        return;

    /* FIXME: Tear down VDM I/O handlers etc. once NtVdmControl exists on amd64 */
    ExFreePoolWithTag(Process->VdmObjects, TAG_KERNEL);
    Process->VdmObjects = NULL;
}

/* ProcessLdtInformation (set). Buffer is captured kernel memory. */
NTSTATUS
NTAPI
PspSetLdtInformation(
    _In_ PEPROCESS Process,
    _In_reads_bytes_(InformationLength) PPROCESS_LDT_INFORMATION LdtInfo,
    _In_ ULONG InformationLength)
{
    NTSTATUS Status;
    ULONG Start, Length;

    if (InformationLength < FIELD_OFFSET(PROCESS_LDT_INFORMATION, LdtEntries))
        return STATUS_INFO_LENGTH_MISMATCH;

    Start = LdtInfo->Start;
    Length = LdtInfo->Length;

    if ((Start % sizeof(LDT_ENTRY)) || (Length % sizeof(LDT_ENTRY)) ||
        (Start >= KI_LDT_MAX_SIZE) || (Length > KI_LDT_MAX_SIZE - Start))
    {
        return STATUS_INVALID_LDT_OFFSET;
    }

    if (InformationLength - FIELD_OFFSET(PROCESS_LDT_INFORMATION, LdtEntries) < Length)
        return STATUS_INFO_LENGTH_MISMATCH;

    if (Length == 0) return STATUS_SUCCESS;

    PspLockLdt();
    Status = PspSetLdtEntriesLocked(Process, Start, Length, LdtInfo->LdtEntries);
    PspUnlockLdt();
    return Status;
}

/* ProcessLdtSize (set): grow with free entries, shrink, or 0 to remove */
NTSTATUS
NTAPI
PspSetLdtSize(
    _In_ PEPROCESS Process,
    _In_ PPROCESS_LDT_SIZE LdtSize)
{
    NTSTATUS Status;
    ULONG Length = LdtSize->Length;

    if ((Length % sizeof(LDT_ENTRY)) || (Length > KI_LDT_MAX_SIZE))
        return STATUS_INVALID_LDT_SIZE;

    PspLockLdt();
    Status = PspUpdateLdt(Process, Length, 0, 0, NULL);
    PspUnlockLdt();
    return Status;
}

/*
 * ProcessLdtInformation (query). Kernel memory only: returns a pool copy of
 * the requested range, clipped to the current LDT, plus the total LDT size.
 * The caller copies it to the user buffer under its own SEH and frees
 * *Snapshot (TAG_LDT) when it is not NULL.
 */
NTSTATUS
NTAPI
PspQueryLdtInformation(
    _In_ PEPROCESS Process,
    _In_ ULONG Start,
    _In_ ULONG Length,
    _Outptr_result_maybenull_ PVOID *Snapshot,
    _Out_ PULONG Copied,
    _Out_ PULONG LdtSize)
{
    PKI_LDT Ldt;
    ULONG Copy = 0, LdtBytes;
    PVOID Buffer = NULL;
    NTSTATUS Status = STATUS_SUCCESS;

    *Snapshot = NULL;
    *Copied = 0;
    *LdtSize = 0;

    if ((Start % sizeof(LDT_ENTRY)) || (Length % sizeof(LDT_ENTRY)))
        return STATUS_INVALID_LDT_OFFSET;

    PspLockLdt();
    Ldt = (PKI_LDT)Process->LdtInformation;
    LdtBytes = Ldt ? Ldt->Size : 0;
    if (Start < LdtBytes) Copy = min(Length, LdtBytes - Start);
    if (Copy)
    {
        Buffer = ExAllocatePoolWithTag(PagedPool, Copy, TAG_LDT);
        if (Buffer) RtlCopyMemory(Buffer, (PUCHAR)Ldt->Entries + Start, Copy);
        else Status = STATUS_INSUFFICIENT_RESOURCES;
    }
    PspUnlockLdt();

    if (!NT_SUCCESS(Status)) return Status;

    *Snapshot = Buffer;
    *Copied = Copy;
    *LdtSize = LdtBytes;
    return STATUS_SUCCESS;
}

/* SYSTEM CALLS **************************************************************/

/*
 * Selectors are full selectors; the RPL/TI bits are ignored, so 0x4-0x7
 * address LDT slot 0, and a zero selector means "no entry". Entries are
 * passed by value, so there is nothing to probe.
 */
NTSTATUS
NTAPI
NtSetLdtEntries(
    _In_ ULONG Selector1,
    _In_ LDT_ENTRY LdtEntry1,
    _In_ ULONG Selector2,
    _In_ LDT_ENTRY LdtEntry2)
{
    PEPROCESS Process = PsGetCurrentProcess();
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Offset1 = Selector1 & ~7UL, Offset2 = Selector2 & ~7UL;

    if ((Selector1 & ~0xFFFFUL) || (Selector2 & ~0xFFFFUL))
        return STATUS_INVALID_LDT_DESCRIPTOR;

    if ((Selector1 && !PspIsLdtDescriptorValid(&LdtEntry1)) ||
        (Selector2 && !PspIsLdtDescriptorValid(&LdtEntry2)))
    {
        return STATUS_INVALID_LDT_DESCRIPTOR;
    }

    PspLockLdt();
    if (Selector1)
        Status = PspSetLdtEntriesLocked(Process, Offset1, sizeof(LDT_ENTRY), &LdtEntry1);
    if (NT_SUCCESS(Status) && Selector2)
        Status = PspSetLdtEntriesLocked(Process, Offset2, sizeof(LDT_ENTRY), &LdtEntry2);
    PspUnlockLdt();

    return Status;
}

/* EOF */
