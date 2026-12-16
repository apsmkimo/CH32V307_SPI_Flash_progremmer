ENTRY(_start)
MEMORY {
    FLASH (rx)  : ORIGIN = 0x08000000, LENGTH = 288K
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 32K
}
_stack_top = ORIGIN(RAM) + LENGTH(RAM);
SECTIONS {
    .init : { KEEP(*(.init)) } > FLASH
    .vector : { KEEP(*(.vector)) . = ALIGN(64); } > FLASH
    .text : {
        *(.text*) *(.rodata*)
        . = ALIGN(4);
    } > FLASH
    .data : {
        _sdata = .;
        *(.data*) *(.sdata*)
        . = ALIGN(8);
        PROVIDE(__global_pointer$ = . + 0x800);
        _edata = .;
    } > RAM AT > FLASH
    _sidata = LOADADDR(.data);
    .bss : {
        _sbss = .;
        *(.sbss*) *(.bss*) *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > RAM
}
