/* SPDX-License-Identifier: GPL-2.0-or-later */
SECTIONS
{
    .text 0 : ALIGN(4096) {
        *(.text.__cfi_check)
        *(.text)
    }
    .plt : ALIGN(16) {
        *(.plt)
    }
    .init.plt : ALIGN(1) {
        *(.init.plt)
    }
    .text.ftrace_trampoline : ALIGN(1) {
        *(.text.ftrace_trampoline)
    }
    .rodata : ALIGN(8) {
        *(.rodata .rodata.*)
    }
    .data : ALIGN(8) {
        *(.data .data.*)
    }
    .bss : ALIGN(8) {
        *(.bss .bss.* COMMON)
    }
    .modinfo : ALIGN(1) {
        *(.modinfo)
    }
    __versions : ALIGN(8) {
        *(__versions)
    }
    .gnu.linkonce.this_module : ALIGN(64) {
        *(.gnu.linkonce.this_module)
    }
}
