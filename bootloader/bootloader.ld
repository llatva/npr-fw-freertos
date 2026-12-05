MEMORY
{
    FLASH (rx) : ORIGIN = 0x08000000, LENGTH = 0x00002000
    RAM   (rwx): ORIGIN = 0x20000000, LENGTH = 0x00010000
}

ENTRY(Reset_Handler)

SECTIONS
{
    .isr_vector :
    {
        KEEP(*(.isr_vector))
    } > FLASH

    .text :
    {
        *(.text*)
        *(.rodata*)
        *(.glue_7)
        *(.glue_7t)
        *(.eh_frame)
    } > FLASH

    .data :
    {
        __data_start__ = .;
        *(.data*)
        __data_end__ = .;
    } > RAM AT > FLASH

    .bss (NOLOAD) :
    {
        __bss_start__ = .;
        *(.bss*)
        *(COMMON)
        __bss_end__ = .;
    } > RAM

    __end__ = .;
    __stack_top__ = ORIGIN(RAM) + LENGTH(RAM);
}
