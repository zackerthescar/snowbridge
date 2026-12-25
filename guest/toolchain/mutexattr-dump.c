/* Print the bytes of a error-checking pthread_mutexattr_t as the guest's libpthread builds it (input of patch-gl-recursive-lock.py). */
#include <pthread.h>
#include <stdio.h>
#include <string.h>
int main(void)
{
    pthread_mutexattr_t a; pthread_mutex_t m; unsigned i;
    memset(&a, 0, sizeof a);
    if (pthread_mutexattr_init(&a) || pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK)) return 1;
    printf("%zu ", sizeof a); for (i = 0; i < sizeof a; ++i) printf("%02x", ((unsigned char *)&a)[i]);
    printf(" relock=%d\n", (pthread_mutex_init(&m, &a), pthread_mutex_lock(&m), pthread_mutex_lock(&m) /* EDEADLK = 11 */));
    return 0;
}
