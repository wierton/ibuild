#include "formatter.hpp"
#include "model.hpp"

#include <sstream>

std::string format_value(int value) {
	std::ostringstream os;
	os << "value=" << model_value(value);
	return os.str();
}
