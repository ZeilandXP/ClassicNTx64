/*
 * PROJECT:     NTKRNL64 (ReactOS kernel, amd64)
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Per-process Local Descriptor Table support for amd64
 *
 * Long mode still honours LDT descriptors for compatibility-mode code,
 * which is what 16-bit Windows (WOW) and DPMI code in NTVDM need.
 * Each process may own a KI_LDT (EPROCESS::LdtInformation). The GDT is
 * per-processor, so on every switch into or out of a process that has an
 * LDT we rewrite this CPU's KGDT64_R0_LDT system descriptor and reload LDTR.
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* FUNCTIONS *****************************************************************/

FORCEINLINE
PKI_LDT
KiGetProcessLdt(
    _In_ PKPROCESS Process)
{
    return (PKI_LDT)((PEPROCESS)Process)->LdtInformation;
}

/*
 * Load the LDT of the given process into the current processor.
 * Interrupts are disabled between reading the pointer and executing LLDT,
 * so an LDT-change IPI acts as a full barrier: once every processor has
 * run the IPI routine, none can still be using the old table.
 */
VOID
NTAPI
KiLoadProcessLdt(
    _In_ PKPROCESS Process)
{
    PKIPCR Pcr;
    PKGDTENTRY64 Entry;
    PKI_LDT Ldt;
    BOOLEAN Enable;

    Enable = KeDisableInterrupts();

    Pcr = (PKIPCR)KeGetPcr();
    Ldt = KiGetProcessLdt(Process);

    if ((Ldt == NULL) || (Ldt->Size == 0))
    {
        __lldt(0);
    }
    else
    {
        /* 16-byte system descriptor: base is the full 64-bit address */
        Entry = KiGetGdtEntry(Pcr->GdtBase, KGDT64_R0_LDT);
        KiInitGdtEntry(Entry, (ULONG64)Ldt->Entries, Ldt->Size, AMD64_LDT, 0);
        __lldt(KGDT64_R0_LDT);
    }

    if (Enable) _enable();
}

#ifdef CONFIG_SMP
static
ULONG_PTR
NTAPI
KiLdtChangeIpiRoutine(
    _In_ ULONG_PTR Argument)
{
    PKPROCESS Process = (PKPROCESS)Argument;

    /* Only processors currently running in the process need a reload */
    if (KeGetCurrentThread()->ApcState.Process == Process)
    {
        KiLoadProcessLdt(Process);
    }

    return 0;
}
#endif

/*
 * Publish a new LDT for a process (NULL removes it) and make every
 * processor that is running the process pick it up. The caller frees the
 * previous table after this returns; this routine must be called at
 * PASSIVE_LEVEL with the caller's LDT lock held.
 */
VOID
NTAPI
KeSetProcessLdt(
    _In_ PKPROCESS Process,
    _In_opt_ PKI_LDT NewLdt)
{
    KIRQL OldIrql;

    /* Publish the pointer; context switches read it with interrupts off */
    InterlockedExchangePointer(&((PEPROCESS)Process)->LdtInformation, NewLdt);

#ifdef CONFIG_SMP
    /* NOTE: KeIpiGenericCall is still a stub on amd64 (see ke/amd64/ipi.c) */
    KeIpiGenericCall(KiLdtChangeIpiRoutine, (ULONG_PTR)Process);
    UNREFERENCED_PARAMETER(OldIrql);
#else
    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    if (KeGetCurrentThread()->ApcState.Process == Process)
    {
        KiLoadProcessLdt(Process);
    }
    KeLowerIrql(OldIrql);
#endif
}

/* EOF */
