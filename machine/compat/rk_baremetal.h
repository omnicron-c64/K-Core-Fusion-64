/* Forced include for the bare-metal build: Circle has no stdio. The Kawari
   flash/SPI debug paths that use files or printing become no-ops. */
#pragma once
#include <stdio.h>
#define printf(...) ((void)0)
#define fprintf(...) ((void)0)
#define sprintf(...) ((void)0)
#define fopen(...) ((FILE *)0)
#define fclose(f) ((void)(f), 0)
#define fseek(...) 0
#define fread(...) 0
#define fwrite(...) 0
#define fputc(...) 0
#define fgetc(...) (-1)
