ENTRY(_start)
PHDRS {
    text PT_LOAD FILEHDR PHDRS FLAGS(5);
    data PT_LOAD FLAGS(6);
    stack PT_GNU_STACK FLAGS(6);
}
SECTIONS {
    . = 0x400000 + SIZEOF_HEADERS;
    .text : { *(.text) } :text
    .rodata : { *(.rodata) } :text
    . = ALIGN(0x1000);
    .data : { *(.data) } :data
    .bss (NOLOAD) : { *(.bss) } :data
    .unexpected : { *(.got .got.plt .igot.plt .iplt .rela.got .rela.iplt) } :text
    ASSERT(SIZEOF(.unexpected) == 0, "unexpected linker-generated sections")
    /DISCARD/ : { *(.comment) *(.note.GNU-stack) *(.note.gnu.property) }
}
