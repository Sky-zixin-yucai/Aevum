    .section .text, "ax", @progbits
    .align 2
    .global task_bootstrap
    .type task_bootstrap, @function

/*
 * A new task enters here through mret with:
 *   a0 = task argument
 *   a1 = task entry address
 *   ra = task_return
 *
 * jalr writes its own return address into ra, so after entry() returns it
 * lands in task_return and leaves the scheduler cleanly.
 */
task_bootstrap:
    /* Force a 4-byte jalr so ra is exactly task_return, even without C. */
    .option push
    .option norvc
    jalr ra, 0(a1)
    .option pop

    .global task_return
    .type task_return, @function
task_return:
    call task_exit_current

1:
    j 1b

    .size task_bootstrap, . - task_bootstrap
    .size task_return, . - task_return
