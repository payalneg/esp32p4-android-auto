#ifdef RPI_HAVE_MBEDTLS
#include "mbedtls/x509.h"

extern int __wrap_mbedtls_x509_get_time(unsigned char **p, const unsigned char *end,
                                        mbedtls_x509_time *tm);

/* ELF dynamic symbol interposition: overrides mbedtls_x509_get_time() inside
 * libmbedx509.so so Google's legacy AAP head-unit cert (UTCTime with -0700 TZ)
 * parses cleanly in mbedTLS 3.6.7. */
int mbedtls_x509_get_time(unsigned char **p, const unsigned char *end,
                          mbedtls_x509_time *tm)
{
    return __wrap_mbedtls_x509_get_time(p, end, tm);
}
#endif
