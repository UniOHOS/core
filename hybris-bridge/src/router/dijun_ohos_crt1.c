/* SPDX-License-Identifier: Apache-2.0 */
#include <stdint.h>

extern int main(int argc, char **argv, char **envp);
extern int __libc_start_main(int (*main_fn)(int, char **, char **),
                             int argc,
                             char **argv,
                             void (*init_dummy)(void),
                             void (*fini_dummy)(void),
                             void (*ldso_dummy)(void));

__attribute__((visibility("default"))) void _dijun_start_c(uintptr_t *sp_p) {
    int argc = (int)sp_p[0];
    char **argv = (char **)(sp_p + 1);
    __libc_start_main(main, argc, argv, 0, 0, 0);
    for (;;) {
        __asm__ __volatile__("brk #1");
    }
}

__attribute__((naked, visibility("default"))) void _start(void) {
    __asm__ __volatile__(
        "bti c\n"
        "mov x29, #0\n"
        "mov x30, #0\n"
        "mov x0, sp\n"
        "and sp, x0, #-16\n"
        "b _dijun_start_c\n"
    );
}
