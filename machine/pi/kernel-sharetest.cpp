/* As kernel-share.cpp, but with the developer's network key, for tests over
   the LAN: make SHARE=test. Private: do not publish. */
#define RK_SHARE 1
#define RK_SHARE_TESTKEY 1
#include "kernel.cpp"
