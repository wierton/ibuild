#include "core.h"
#include "stats.h"

#include <math.h>

double core_score(double value) {
	return sqrt(value) + stats_bias();
}
