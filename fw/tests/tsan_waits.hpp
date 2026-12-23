// Included before everything in a ThreadSanitizer build (CMakeLists.txt, FW_SANITIZE). libstdc++ waits on the steady
// clock with pthread_cond_clockwait and its like, which GCC 11's ThreadSanitizer does not know: it misses that the
// mutex is given back while waiting, and reports locks and races that are not there. Without them libstdc++ waits
// with the calls it knows.
#pragma once

#include <bits/c++config.h>

#undef _GLIBCXX_USE_PTHREAD_COND_CLOCKWAIT
#undef _GLIBCXX_USE_PTHREAD_MUTEX_CLOCKLOCK
#undef _GLIBCXX_USE_PTHREAD_RWLOCK_CLOCKLOCK
