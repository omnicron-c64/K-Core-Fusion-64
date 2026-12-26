/* SPDX-License-Identifier: GPL-2.0-or-later
 * The web page (web/index.html) as data. */
    .section .rodata.web_page, "a"
    .globl web_page, web_page_end
    .balign 8
web_page:
    .incbin "web/index.html"
web_page_end:
