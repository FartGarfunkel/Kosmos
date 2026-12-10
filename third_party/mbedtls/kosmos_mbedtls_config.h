/* Kosmos additions to Mbed TLS's default configuration (MBEDTLS_USER_CONFIG_FILE, parity1).
 * The HTTP client (engine/http.cpp) runs requests on several threads: Mbed TLS's shared state (PSA crypto) needs its
 * threading layer. POSIX: pthreads. Windows has no built-in threading backend in 3.6: http.cpp serialises TLS
 * requests there instead (CPPHTTPLIB_MBEDTLS_SINGLE_THREADED). */
#if !defined(_WIN32)
#define MBEDTLS_THREADING_C
#define MBEDTLS_THREADING_PTHREAD
#endif
