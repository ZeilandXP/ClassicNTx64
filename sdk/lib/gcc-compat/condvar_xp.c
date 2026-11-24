/*
 * PROJECT:     NTKRNL64 build compatibility
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     XP-level replacements for the Vista condition-variable imports
 *              that newer MinGW-w64 libgcc (win32 thread model, gthr-win32-cond)
 *              references. ReactOS's kernel32 targets NT 5.2 and does not
 *              export them, so C++ programs would otherwise fail to link.
 *
 * The CONDITION_VARIABLE pointer slot lazily holds a heap object made of a
 * critical section, a waiter count and a semaphore. Spurious wakeups are
 * allowed by the condition-variable contract, which keeps this simple.
 */

#include <windef.h>
#include <winbase.h>

typedef struct _COMPAT_CONDVAR
{
    CRITICAL_SECTION Lock;
    LONG Waiters;           /* blocked waiters not yet released */
    HANDLE Semaphore;
} COMPAT_CONDVAR, *PCOMPAT_CONDVAR;

static
PCOMPAT_CONDVAR
CompatGetCondVar(PRTL_CONDITION_VARIABLE ConditionVariable)
{
    PCOMPAT_CONDVAR Cv = (PCOMPAT_CONDVAR)ConditionVariable->Ptr;
    PCOMPAT_CONDVAR New, Old;

    if (Cv) return Cv;

    New = HeapAlloc(GetProcessHeap(), 0, sizeof(*New));
    if (!New) return NULL;

    New->Semaphore = CreateSemaphoreW(NULL, 0, MAXLONG, NULL);
    if (!New->Semaphore)
    {
        HeapFree(GetProcessHeap(), 0, New);
        return NULL;
    }
    InitializeCriticalSection(&New->Lock);
    New->Waiters = 0;

    Old = InterlockedCompareExchangePointer(&ConditionVariable->Ptr, New, NULL);
    if (Old)
    {
        /* Another thread won the race */
        DeleteCriticalSection(&New->Lock);
        CloseHandle(New->Semaphore);
        HeapFree(GetProcessHeap(), 0, New);
        return Old;
    }
    return New;
}

static
VOID
WINAPI
CompatInitializeConditionVariable(PRTL_CONDITION_VARIABLE ConditionVariable)
{
    ConditionVariable->Ptr = NULL;
}

static
VOID
WINAPI
CompatWakeConditionVariable(PRTL_CONDITION_VARIABLE ConditionVariable)
{
    PCOMPAT_CONDVAR Cv = (PCOMPAT_CONDVAR)ConditionVariable->Ptr;

    if (!Cv) return; /* nobody has ever waited */

    EnterCriticalSection(&Cv->Lock);
    if (Cv->Waiters > 0)
    {
        Cv->Waiters--;
        ReleaseSemaphore(Cv->Semaphore, 1, NULL);
    }
    LeaveCriticalSection(&Cv->Lock);
}

static
VOID
WINAPI
CompatWakeAllConditionVariable(PRTL_CONDITION_VARIABLE ConditionVariable)
{
    PCOMPAT_CONDVAR Cv = (PCOMPAT_CONDVAR)ConditionVariable->Ptr;
    LONG Count;

    if (!Cv) return;

    EnterCriticalSection(&Cv->Lock);
    Count = Cv->Waiters;
    Cv->Waiters = 0;
    if (Count > 0) ReleaseSemaphore(Cv->Semaphore, Count, NULL);
    LeaveCriticalSection(&Cv->Lock);
}

static
BOOL
WINAPI
CompatSleepConditionVariableCS(PRTL_CONDITION_VARIABLE ConditionVariable,
                               PCRITICAL_SECTION CriticalSection,
                               DWORD Milliseconds)
{
    PCOMPAT_CONDVAR Cv = CompatGetCondVar(ConditionVariable);
    DWORD Result;
    BOOL Woken = TRUE;

    if (!Cv)
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }

    /* Register before releasing the caller's lock, so no wake is lost */
    EnterCriticalSection(&Cv->Lock);
    Cv->Waiters++;
    LeaveCriticalSection(&Cv->Lock);

    LeaveCriticalSection(CriticalSection);
    Result = WaitForSingleObject(Cv->Semaphore, Milliseconds);

    if (Result != WAIT_OBJECT_0)
    {
        EnterCriticalSection(&Cv->Lock);
        if (WaitForSingleObject(Cv->Semaphore, 0) == WAIT_OBJECT_0)
        {
            /* A wake was issued after the timeout: take it */
        }
        else
        {
            /* Nobody released us: we are still counted, so withdraw */
            Cv->Waiters--;
            Woken = FALSE;
        }
        LeaveCriticalSection(&Cv->Lock);
    }

    EnterCriticalSection(CriticalSection);

    if (!Woken) SetLastError(ERROR_TIMEOUT);
    return Woken;
}

/* The import-address slots libgcc's dllimport references resolve to */
PVOID __imp_InitializeConditionVariable = (PVOID)CompatInitializeConditionVariable;
PVOID __imp_WakeConditionVariable = (PVOID)CompatWakeConditionVariable;
PVOID __imp_WakeAllConditionVariable = (PVOID)CompatWakeAllConditionVariable;
PVOID __imp_SleepConditionVariableCS = (PVOID)CompatSleepConditionVariableCS;
