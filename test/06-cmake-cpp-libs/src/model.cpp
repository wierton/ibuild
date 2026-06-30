#include "model.hpp"

#include <numeric>
#include <vector>

int model_value(int seed) {
	std::vector<int> values = {seed, 2, 3, 5};
	return std::accumulate(values.begin(), values.end(), 0);
}
