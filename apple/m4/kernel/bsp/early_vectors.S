/*
 * Install the kernel exception vector table after the boot MMU is on.
 * Lives in .init and uses an absolute literal pool (same reason as 8gen3).
 */
    .section ".bootvec"
    .align 3
    .global apple_m4_install_vectors
    .type apple_m4_install_vectors, %function
apple_m4_install_vectors:
    ldr x0, =interrupt_table_start
    msr vbar_el1, x0
    isb
    ret
    .size apple_m4_install_vectors, . - apple_m4_install_vectors
