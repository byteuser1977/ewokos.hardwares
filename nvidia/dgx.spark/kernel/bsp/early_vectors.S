/*
 * Install the kernel's real exception vector table after the boot MMU is on.
 * Lives in .bootvec with an absolute literal (no C GOT reference).
 */
    .section ".bootvec"
    .align 3
    .global dgx_install_vectors
    .type dgx_install_vectors, %function
dgx_install_vectors:
    ldr x0, =interrupt_table_start
    msr vbar_el1, x0
    isb
    ret
    .size dgx_install_vectors, . - dgx_install_vectors

/*
 * GB10 logical core id from MPIDR, resolved against the core table the
 * loader extracted from ACPI MADT (boot core first).  Read straight from the
 * bootinfo page at its physical address: at kernel entry the MMU is off.
 * Returns the logical id in x0; a core not in the table parks instead of
 * entering the kernel with a bogus id.  Clobbers x0-x5.
 */
    .section ".init"
    .align 3
    .global dgx_resolve_core_id
    .type dgx_resolve_core_id, %function
dgx_resolve_core_id:
    /* PSCI CPU_ON hands each secondary its logical id in context_id (x0). */
    lsr x4, x0, #16
    mov w2, #0x5A5A
    cmp w4, w2
    b.ne .Ldgx_boot_core_id
    and x0, x0, #0xFFFF
    ret
.Ldgx_boot_core_id:
    mrs x1, mpidr_el1
    and x1, x1, #0xffffff

    ldr x2, =0x80480000            /* DGX_BOOTINFO_PHYS */
    ldr w3, [x2, #0]               /* DGX_BOOTINFO_OFF_MAGIC */
    mov w4, #0x5347
    movk w4, #0x4b50, lsl #16      /* DGX_BOOTINFO_MAGIC 0x4b505347 */
    cmp w3, w4
    b.ne 1f
    ldr w3, [x2, #4]               /* DGX_BOOTINFO_OFF_VERSION */
    cmp w3, #1
    b.lt 1f
    ldr w4, [x2, #8]               /* DGX_BOOTINFO_OFF_CORE_COUNT */
    cbz w4, 1f
    cmp w4, #24                    /* DGX_MAX_CORES */
    b.ls 2f
    mov w4, #24
2:
    add x2, x2, #16                /* DGX_BOOTINFO_OFF_CORE_MPIDR */
    mov x0, #0
3:
    ldr x5, [x2, x0, lsl #3]
    cmp x5, x1
    b.eq 9f
    add x0, x0, #1
    cmp x0, x4
    b.lt 3b
4:
    wfi
    b 4b
1:
    mov x0, #0
9:
    ret
    .size dgx_resolve_core_id, . - dgx_resolve_core_id

/*
 * Common aarch64 boot hooks (weak defaults live in arch boot.S/system.S).
 */
    .section ".init"
    .align 3
    .global arch_boot_entry
    .type arch_boot_entry, %function
arch_boot_entry:
    b dgx_resolve_core_id
    .size arch_boot_entry, . - arch_boot_entry

    .section ".init"
    .align 3
    .global arch_el2_boot_init
    .type arch_el2_boot_init, %function
arch_el2_boot_init:
    mov x0, #0xD
    msr S3_4_C12_C9_5, x0        /* ICC_SRE_EL2: SRE|DIB|DFB */
    isb
    mov x0, #0
    msr CNTVOFF_EL2, x0
    isb
    ret
    .size arch_el2_boot_init, . - arch_el2_boot_init

    .section ".text"
    .align 3
    .global arch_core_id
    .type arch_core_id, %function
arch_core_id:
    mrs x0, tpidr_el1
    ret
    .size arch_core_id, . - arch_core_id
