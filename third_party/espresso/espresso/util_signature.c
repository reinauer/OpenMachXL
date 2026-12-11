/* Module:util_signature.c
 * Purpose:
 *	contains miscellaneous utility routines
 * Routines:
 * void set_time_limit(seconds)
 *	sets the cpu time limit
 * int sf_equal():
 *	 checks equlaity of two set families.
 * int print_cover():
 *	prints cover.
 * int time_usage():
 *	current time usage.
 *	Initialized on the first call.
 */

#include <stdio.h>
#include <math.h>
#include "espresso.h"
#include "signature.h"
#ifndef _WIN32
#include <sys/time.h>
#include <sys/resource.h>
#endif

void set_time_limit(int seconds)
{
#ifdef _WIN32
    (void)seconds; /* no CPU time limit */
#else
    struct rlimit limit;

    if (seconds < 0 || getrlimit(RLIMIT_CPU, &limit) != 0)
        return;
    limit.rlim_cur = (rlim_t)seconds;
    if (limit.rlim_max != RLIM_INFINITY && limit.rlim_cur > limit.rlim_max)
        limit.rlim_cur = limit.rlim_max;
    (void)setrlimit(RLIMIT_CPU, &limit);
#endif
}

void print_cover(pset_family F, char * name)
{
    pcube last, p;
    printf("%s:\t %d\n", name, F->count);
    foreach_set(F, last, p) {
        print_cube(stdout, p, "~0");
    }
    printf("\n\n");
}

/* sf_equal: Check equality of two set families */
int sf_equal(pset_family F1, pset_family F2)
{
    int i, equal = TRUE;
    int count = F1->count;
    pcube *list1, *list2;

    if (F1->count != F2->count) {
        return (FALSE);
    }

    list1 = sf_sort(F1, descend);
    list2 = sf_sort(F2, descend);

    for (i = 0; i < count; i++) {
        if (!setp_equal(list1[i], list2[i])) {
            equal = FALSE;
            break;
        }
    }

    FREE(list1);
    FREE(list2);
    return equal;
}

/* time_usage:
 * 	Initialized on first call. Prints current time usage.
 */
int time_usage(char * name)
{
    static int time_init;
    int time_current;
    static int flag = 1;

    if (flag) {
        time_init = ptime();
        flag = 0;
        return time_init;
    }

    time_current = ptime();

    printf("%s\t %d\n", name, (time_current - time_init) / 1000);

    return time_current;
}

/* s_totals : add time spent in the function and update call count */
void s_totals(long time, int i)
{
    time = ptime() - time;
    total_time[i] += time;
    total_calls[i]++;
}

void s_runtime(long total)
{
    int i;
    long temp;

    for (i = 0; i < TIME_COUNT; i++) {
        if (total_calls[i] != 0) {
            temp = 100 * total_time[i];
            printf("# %s\t%2d call(s) for %s ( %2ld.%01ld%% )\n", total_name[i],
                   total_calls[i], print_time(total_time[i]), temp / total,
                   (10 * (temp % total)) / total);
        }
    }
}
