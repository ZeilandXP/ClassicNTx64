/*
 * PROJECT:     NTKRNL64 API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Regression test for SEH around bad user buffers
 *
 * On GCC/amd64 builds, PSEH records a try region as the address range
 * between two labels. GCC used to move user-buffer accesses out of that
 * range and to keep the exception code in a register the unwind discards.
 * The kernel then either crashed with a last-chance page fault or returned
 * STATUS_SUCCESS for a buffer it could not write. These checks exercise
 * both kernel-mode SEH (through NtQueryInformationProcess) and user-mode SEH.
 */

#include "precomp.h"

#define UNMAPPED_ADDRESS ((PVOID)(ULONG_PTR)0x10000000)

static
NTSTATUS
UserRead(PVOID Address)
{
    NTSTATUS Status = STATUS_SUCCESS;

    _SEH2_TRY
    {
        (void)*(volatile ULONG *)Address;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    return Status;
}

static
NTSTATUS
Query(PROCESSINFOCLASS Class, PVOID Buffer, ULONG Length)
{
    return NtQueryInformationProcess(NtCurrentProcess(), Class, Buffer, Length, NULL);
}

START_TEST(SehUserBuffer)
{
    MEMORY_BASIC_INFORMATION Mbi;
    PVOID NearProbe;

    /* The test relies on this address being free */
    if (VirtualQuery(UNMAPPED_ADDRESS, &Mbi, sizeof(Mbi)) != sizeof(Mbi) ||
        Mbi.State != MEM_FREE)
    {
        skip("Test address is in use\n");
        return;
    }

    /* User-mode SEH */
    ok_hex(UserRead(UNMAPPED_ADDRESS), STATUS_ACCESS_VIOLATION);
    ok_hex(UserRead((PVOID)8), STATUS_ACCESS_VIOLATION);

    /* Kernel probing: misaligned and out-of-range buffers */
    ok_hex(Query(ProcessTimes, (PVOID)2, sizeof(KERNEL_USER_TIMES)), STATUS_DATATYPE_MISALIGNMENT);
#ifdef _WIN64
    NearProbe = (PVOID)(ULONG_PTR)(0x7FFFFFFF0000ULL - 8);
#else
    NearProbe = (PVOID)(ULONG_PTR)(0x7FFF0000UL - 8);
#endif
    ok_hex(Query(ProcessTimes, NearProbe, sizeof(KERNEL_USER_TIMES)), STATUS_ACCESS_VIOLATION);

    /* Kernel-mode SEH: faults while writing to unmapped user memory */
    ok_hex(Query(ProcessTimes, NULL, sizeof(KERNEL_USER_TIMES)), STATUS_ACCESS_VIOLATION);
    ok_hex(Query(ProcessHandleCount, UNMAPPED_ADDRESS, sizeof(ULONG)), STATUS_ACCESS_VIOLATION);
    ok_hex(Query(ProcessHandleCount, (PVOID)4, sizeof(ULONG)), STATUS_ACCESS_VIOLATION);

    /* Kernel-mode SEH on the set path: capture from an unmapped buffer */
    ok_hex(NtSetInformationProcess(NtCurrentProcess(), ProcessQuotaLimits,
                                   UNMAPPED_ADDRESS, sizeof(QUOTA_LIMITS)),
           STATUS_ACCESS_VIOLATION);
}
