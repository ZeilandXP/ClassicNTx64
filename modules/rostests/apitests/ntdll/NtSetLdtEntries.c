/*
 * PROJECT:     NTKRNL64 API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for NtSetLdtEntries and the LDT process information classes
 *
 * On amd64 the test installs a 16-bit code and a 16-bit data descriptor in
 * the process LDT, far-calls into the 16-bit code from a small 64-bit stub
 * placed below 4 GB, and checks the value the 16-bit code read through the
 * LDT data segment. That proves the descriptors were accepted, that LDTR was
 * loaded for this process, and that segment bases are honoured.
 */

#include "precomp.h"

#ifdef _M_AMD64

#define LDT_CODE_SEL    0x0F    /* LDT index 1, RPL 3 */
#define LDT_DATA_SEL    0x17    /* LDT index 2, RPL 3 */
#define USER_DATA_SEL   0x2B    /* KGDT64_R3_DATA | RPL 3 */

#define LOW_REGION_SIZE 0x10000
#define CODE16_OFFSET   0x100
#define DATA16_OFFSET   0x800
#define STACK_TOP       0xFF00
#define MAGIC           0x4C445431  /* 'LDT1' */

static
LDT_ENTRY
MakeDescriptor(ULONG Base, ULONG Limit, ULONG Type, ULONG Dpl, BOOLEAN Big, BOOLEAN Long)
{
    LDT_ENTRY Entry;

    RtlZeroMemory(&Entry, sizeof(Entry));
    Entry.LimitLow = (USHORT)(Limit & 0xFFFF);
    Entry.BaseLow = (USHORT)(Base & 0xFFFF);
    Entry.HighWord.Bits.BaseMid = (Base >> 16) & 0xFF;
    Entry.HighWord.Bits.Type = Type;
    Entry.HighWord.Bits.Dpl = Dpl;
    Entry.HighWord.Bits.Pres = 1;
    Entry.HighWord.Bits.LimitHi = (Limit >> 16) & 0xF;
    Entry.HighWord.Bits.Reserved_0 = Long;
    Entry.HighWord.Bits.Default_Big = Big;
    Entry.HighWord.Bits.BaseHi = (Base >> 24) & 0xFF;
    return Entry;
}

/* Builds the 64-bit stub and 16-bit routine; returns the stub entry point */
static
PVOID
BuildCode(PUCHAR Low)
{
    PUCHAR p = Low;
    PUCHAR FarPtr;
    PUCHAR c;
    ULONG64 StackTop = (ULONG64)(Low + STACK_TOP);
    LONG Rel;

    /* 64-bit stub: switch to the low stack and far-call the 16-bit code */
    *p++ = 0x53;                                    /* push rbx */
    *p++ = 0x48; *p++ = 0x89; *p++ = 0xE3;          /* mov rbx, rsp */
    *p++ = 0x48; *p++ = 0xBC;                       /* mov rsp, imm64 */
    RtlCopyMemory(p, &StackTop, 8); p += 8;
    *p++ = 0xFF; *p++ = 0x1D;                       /* call fword ptr [rip+rel32] */
    FarPtr = p + 4 + 5;                             /* after this insn and the next 5 bytes */
    Rel = (LONG)(FarPtr - (p + 4));
    RtlCopyMemory(p, &Rel, 4); p += 4;
    *p++ = 0x48; *p++ = 0x89; *p++ = 0xDC;          /* mov rsp, rbx */
    *p++ = 0x5B;                                    /* pop rbx */
    *p++ = 0xC3;                                    /* ret */
    ok(p == FarPtr, "Stub layout error\n");

    /* m16:32 far pointer: offset 0 in the 16-bit code segment */
    *(PULONG)p = 0; p += 4;
    *(PUSHORT)p = LDT_CODE_SEL; p += 2;

    /* 16-bit code, executed with CS = LDT_CODE_SEL */
    c = Low + CODE16_OFFSET;
    *c++ = 0xB8; *(PUSHORT)c = LDT_DATA_SEL; c += 2; /* mov ax, LDT_DATA_SEL */
    *c++ = 0x8E; *c++ = 0xC0;                       /* mov es, ax */
    *c++ = 0x66; *c++ = 0x26; *c++ = 0xA1;          /* mov eax, es:[0000] */
    *c++ = 0x00; *c++ = 0x00;
    *c++ = 0xBA; *(PUSHORT)c = USER_DATA_SEL; c += 2; /* mov dx, USER_DATA_SEL */
    *c++ = 0x8E; *c++ = 0xC2;                       /* mov es, dx */
    *c++ = 0x66; *c++ = 0xCB;                       /* o32 retf */

    return Low;
}

static
VOID
TestDescriptorValidation(ULONG Base)
{
    NTSTATUS Status;
    LDT_ENTRY Entry, Zero;

    RtlZeroMemory(&Zero, sizeof(Zero));

    /* DPL 0 is rejected */
    Entry = MakeDescriptor(Base, 0xFFF, 0x12, 0, FALSE, FALSE);
    Status = NtSetLdtEntries(LDT_DATA_SEL, Entry, 0, Zero);
    ok_hex(Status, STATUS_INVALID_LDT_DESCRIPTOR);

    /* 64-bit code segments are rejected */
    Entry = MakeDescriptor(Base, 0xFFF, 0x1A, 3, FALSE, TRUE);
    Status = NtSetLdtEntries(LDT_CODE_SEL, Entry, 0, Zero);
    ok_hex(Status, STATUS_INVALID_LDT_DESCRIPTOR);

    /* System descriptors (here a 64-bit call gate type) are rejected */
    Entry = MakeDescriptor(Base, 0xFFF, 0x0C, 3, FALSE, FALSE);
    Status = NtSetLdtEntries(LDT_CODE_SEL, Entry, 0, Zero);
    ok_hex(Status, STATUS_INVALID_LDT_DESCRIPTOR);

    /* Conforming code is rejected */
    Entry = MakeDescriptor(Base, 0xFFF, 0x1E, 3, FALSE, FALSE);
    Status = NtSetLdtEntries(LDT_CODE_SEL, Entry, 0, Zero);
    ok_hex(Status, STATUS_INVALID_LDT_DESCRIPTOR);

    /* Selectors beyond 16 bits are rejected */
    Entry = MakeDescriptor(Base, 0xFFF, 0x12, 3, FALSE, FALSE);
    Status = NtSetLdtEntries(0x10017, Entry, 0, Zero);
    ok_hex(Status, STATUS_INVALID_LDT_DESCRIPTOR);
}

static
VOID
TestInformationClasses(LDT_ENTRY Code, LDT_ENTRY Data)
{
    NTSTATUS Status;
    struct
    {
        ULONG Start;
        ULONG Length;
        LDT_ENTRY Entries[2];
    } Info;
    ULONG ReturnLength = 0;

    /* Query back slots 1 and 2 */
    RtlZeroMemory(&Info, sizeof(Info));
    Info.Start = LDT_CODE_SEL & ~7;
    Info.Length = 2 * sizeof(LDT_ENTRY);
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessLdtInformation,
                                       &Info,
                                       sizeof(Info),
                                       &ReturnLength);
    ok_hex(Status, STATUS_SUCCESS);
    ok_long(Info.Length, 3 * sizeof(LDT_ENTRY));
    ok_long(ReturnLength, sizeof(Info));
    /* The CPU sets the Accessed bit (type bit 0) when a selector is loaded */
    Info.Entries[0].HighWord.Bits.Type &= ~1;
    Info.Entries[1].HighWord.Bits.Type &= ~1;
    ok(RtlEqualMemory(&Info.Entries[0], &Code, sizeof(Code)), "Code descriptor mismatch\n");
    ok(RtlEqualMemory(&Info.Entries[1], &Data, sizeof(Data)), "Data descriptor mismatch\n");

    /* A buffer shorter than the header plus one entry is rejected up front */
    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessLdtInformation,
                                       &Info,
                                       sizeof(PROCESS_LDT_INFORMATION) - 1,
                                       NULL);
    ok_hex(Status, STATUS_INFO_LENGTH_MISMATCH);

    /* Misaligned starts are rejected */
    Info.Start = 4;
    Info.Length = sizeof(LDT_ENTRY);
    Status = NtSetInformationProcess(NtCurrentProcess(),
                                     ProcessLdtInformation,
                                     &Info,
                                     FIELD_OFFSET(PROCESS_LDT_INFORMATION, LdtEntries) + sizeof(LDT_ENTRY));
    ok_hex(Status, STATUS_INVALID_LDT_OFFSET);
}

START_TEST(NtSetLdtEntries)
{
    NTSTATUS Status;
    PVOID BaseAddress = (PVOID)(ULONG_PTR)0x10000000;
    SIZE_T Size = LOW_REGION_SIZE;
    PUCHAR Low;
    LDT_ENTRY Code, Data;
    ULONG (*Stub)(VOID);
    ULONG Result;
    PROCESS_LDT_SIZE LdtSize;

    /* Code, data and stack must all be addressable with 32-bit offsets */
    Status = NtAllocateVirtualMemory(NtCurrentProcess(),
                                     &BaseAddress,
                                     0,
                                     &Size,
                                     MEM_RESERVE | MEM_COMMIT,
                                     PAGE_EXECUTE_READWRITE);
    if (!NT_SUCCESS(Status) || ((ULONG_PTR)BaseAddress + Size > 0x100000000ULL))
    {
        skip("Could not allocate memory below 4 GB (0x%lx)\n", Status);
        return;
    }
    Low = BaseAddress;

    TestDescriptorValidation((ULONG)(ULONG_PTR)Low);

    Stub = (ULONG (*)(VOID))BuildCode(Low);
    *(PULONG)(Low + DATA16_OFFSET) = MAGIC;

    Code = MakeDescriptor((ULONG)(ULONG_PTR)(Low + CODE16_OFFSET), 0xFFF, 0x1A, 3, FALSE, FALSE);
    Data = MakeDescriptor((ULONG)(ULONG_PTR)(Low + DATA16_OFFSET), 0xF, 0x12, 3, FALSE, FALSE);

    Status = NtSetLdtEntries(LDT_CODE_SEL, Code, LDT_DATA_SEL, Data);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        skip("NtSetLdtEntries failed\n");
        goto Cleanup;
    }

    /* Run the 16-bit code; a context switch in between must keep the LDT */
    Sleep(1);
    Result = Stub();
    ok_hex(Result, MAGIC);

    TestInformationClasses(Code, Data);

    /* Remove the LDT again */
    LdtSize.Length = 0;
    Status = NtSetInformationProcess(NtCurrentProcess(), ProcessLdtSize, &LdtSize, sizeof(LdtSize));
    ok_hex(Status, STATUS_SUCCESS);

Cleanup:
    Size = 0;
    NtFreeVirtualMemory(NtCurrentProcess(), &BaseAddress, &Size, MEM_RELEASE);
}

#else

START_TEST(NtSetLdtEntries)
{
    skip("NTKRNL64 LDT test is amd64-only\n");
}

#endif /* _M_AMD64 */
