/* policy.h - which QUEUED job runs next. */
#ifndef POLICY_H
#define POLICY_H

#include <time.h>

#include "jobtable.h"

#define AGING_SECONDS 10

Job *policy_next(time_t now, int *effective);

#endif
