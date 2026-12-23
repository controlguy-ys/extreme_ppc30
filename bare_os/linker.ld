/*
 * Linker script for PPC30-BareOS v1.0 (standalone ARMv7-A bare-metal image).
 * Loaded and executed at physical DDR3 address 0x8E000000 with MMU off.
 */
ENTRY(_vectors)

MEMORY
{
	RAM (rwx) : ORIGIN = 0x8E000000, LENGTH = 0x00080000
}

SECTIONS
{
	. = 0x8E000000;

	.text.vectors : ALIGN(32)
	{
		KEEP(*(.text.vectors))
	} > RAM

	.text : ALIGN(16)
	{
		*(.text .text.*)
	} > RAM

	.rodata : ALIGN(16)
	{
		*(.rodata .rodata.*)
	} > RAM

	.data : ALIGN(16)
	{
		*(.data .data.*)
	} > RAM

	.bss (NOLOAD) : ALIGN(16)
	{
		__bss_start = .;
		*(.bss .bss.* COMMON)
		. = ALIGN(16);
		__bss_end = .;
	} > RAM

	/DISCARD/ :
	{
		*(.ARM.exidx* .ARM.extab* .comment .note*)
	}
}
