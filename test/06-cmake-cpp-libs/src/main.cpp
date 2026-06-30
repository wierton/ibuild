#include "formatter.hpp"

#include <iostream>
#include <thread>

int main() {
	std::thread worker([] {
		std::cout << format_value(7) << "\n";
	});
	worker.join();
	return 0;
}
