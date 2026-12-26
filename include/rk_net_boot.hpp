/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RK_NET_BOOT_HPP
#define RK_NET_BOOT_HPP
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#ifndef RK_BOOT_MAX
#define RK_BOOT_MAX (1024*1024)
#endif
static constexpr unsigned RK_BOOT_MAX_BYTES=RK_BOOT_MAX;
static constexpr unsigned RK_BOOT_MIN_BYTES=65536;
#define RK_BOOT_TARGET "RK-RAD-PI3B-AARCH64-v1"
#ifndef RK_DIAG_VERSION
#define RK_DIAG_VERSION "0.26"
#endif
#define RK_BOOT_IMAGE_VERSION "RK-RAD-VERSION:" RK_DIAG_VERSION
static inline bool rk_boot_commit_command(bool post,const char *params,const char *body,
    const char *key,const char *boot_id,uint32_t crc) {
    if(!post || !params || *params || !body || strlen(body)!=78 || !key || strlen(key)!=32
       || !boot_id || strlen(boot_id)!=16) return false;
    if(strncmp(body,"token=",6) || memcmp(body+6,key,32) || strncmp(body+38,"&boot_id=",9)
       || memcmp(body+47,boot_id,16) || strncmp(body+63,"&crc32=",7)) return false;
    uint32_t parsed=0;
    for(unsigned i=70;i<78;++i) {
        const char c=body[i]; unsigned digit;
        if(c>='0' && c<='9') digit=unsigned(c-'0');
        else if(c>='a' && c<='f') digit=unsigned(c-'a'+10);
        else if(c>='A' && c<='F') digit=unsigned(c-'A'+10);
        else return false;
        parsed=(parsed<<4)|digit;
    }
    return parsed==crc;
}
static inline bool rk_boot_part_header(const char *header,const char *expected) {
    if(!header || !expected) return false;
    // Circle includes the initial MIME boundary in the first part's header.
    if(header[0]=='-' && header[1]=='-') {
        const char *line=strstr(header,"\r\n");
        if(!line || line-header>102) return false;
        for(const char *p=header+2;p<line;++p)
            if(!((*p>='a' && *p<='z') || (*p>='A' && *p<='Z')
                || (*p>='0' && *p<='9') || *p=='-')) return false;
        header=line+2;
    }
    return !strcmp(header,expected);
}
static inline uint32_t rk_crc32(const uint8_t *p,size_t length) {
    uint32_t crc=UINT32_MAX;
    while(length--) {
        crc^=*p++;
        for(unsigned i=0;i<8;++i) crc=(crc>>1)^(UINT32_C(0xedb88320)&uint32_t(-int32_t(crc&1)));
    }
    return ~crc;
}
/* Exact binary control part: 32 ASCII key bytes + 4 LE length + 4 LE CRC32.
 * Control key authenticates the operation on the private LAN. CRC is integrity
 * checking for transfer/copy errors, not a cryptographic image signature. */
static inline uint32_t rk_boot_le32(const uint8_t *p) {
    return uint32_t(p[0])|(uint32_t(p[1])<<8)|(uint32_t(p[2])<<16)|(uint32_t(p[3])<<24);
}
static inline bool rk_boot_validate(const uint8_t *control,size_t control_bytes,
    const uint8_t *image,size_t image_bytes,const char *key) {
    if(!control || control_bytes!=40 || !image || !key || strlen(key)!=32) return false;
    if(memcmp(control,key,32) || image_bytes<RK_BOOT_MIN_BYTES || image_bytes>RK_BOOT_MAX_BYTES
       || (image_bytes&3) || rk_boot_le32(control+32)!=image_bytes) return false;
    // Pinned Circle Step44.3 startup64.S begins MRS x0, CurrentEL.
    if(rk_boot_le32(image)!=UINT32_C(0xd5384240)) return false;
    bool target=false;
    const size_t marker_bytes=sizeof(RK_BOOT_TARGET); // include terminating NUL
    for(size_t i=0;i+marker_bytes<=image_bytes;++i)
        if(!memcmp(image+i,RK_BOOT_TARGET,marker_bytes)) { target=true; break; }
    return target && rk_crc32(image,image_bytes)==rk_boot_le32(control+36);
}
#endif
