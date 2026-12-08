/*
 * Minimal seL4 user payload, executed as a *separate* ELF process by
 * exec_test.c.  It does not use libc or sel4runtime: it talks to the
 * kernel directly through the x86-64 syscall ABI.
 *
 * Two 8-byte immediates are placeholders patched by the loader (exec_test.c)
 * before the ELF is loaded:
 *
 *   CAP_MAGIC    -> cptr of the endpoint in the child's cspace
 *   RESULT_MAGIC -> value put in MR0 (the "exit code")
 *
 * x86-64 seL4 syscall ABI (see kernel registerset.h):
 *   rdx = syscall number, rdi = cap, rsi = msginfo,
 *   r10/r8/r9/r15 = MR0..MR3
 */

    .text
    .globl _start
_start:
    movabs $0x1122334455667788, %rdi    /* CAP_MAGIC */
    mov    $1, %esi                    /* msginfo: length = 1 */
    movabs $0x2a2a2a2a2a2a2a2a, %r10    /* RESULT_MAGIC -> MR0 */
    mov    $-3, %rdx                   /* seL4_SysSend */
    mov    %rsp, %rbx
    syscall
    mov    %rbx, %rsp
1:  jmp    1b
