/* EchOS UI atlas. See scripts/make-ui-font.py and user/assets/OFL.txt. */
.section .rodata
.global gx_font_data
gx_font_data:
.incbin "user/assets/ui-font.bin"
.if (. - gx_font_data) != 95 * (163 * 2 + 289 + 109)
.error "Invalid EchOS UI atlas size"
.endif
.section .note.GNU-stack,"",@progbits
