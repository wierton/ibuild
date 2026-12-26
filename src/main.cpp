#include <iostream>
#include <string>
#include <vector>

#include "trace.h"

static void usage(const char *argv0) {
	std::cerr
		<< "Usage: " << argv0 << " <subcommand> [options]\n"
		<< "       " << argv0 << " -o <Makefile> [--] <command> [args...]\n"
		<< "\nSubcommands:\n"
		<< "  trace      Run a command and write a JSON build trace.\n"
		<< "  analyze    Analyze a JSON trace produced by `ibuild trace`.\n"
		<< "\nGlobal options:\n"
		<< "  -h, --help Show this help and exit.\n"
		<< "\nExamples:\n"
		<< "  " << argv0 << " -o build.mk make -j4\n"
		<< "  " << argv0 << " trace -- cmake --build build -j\n"
		<< "  " << argv0 << " analyze\n"
		<< "  " << argv0 << " analyze --show-summary\n"
		<< "\nUse `" << argv0 << " trace --help` or `" << argv0
		<< " analyze --help` for subcommand options.\n";
}

static int dispatch_subcommand(int argc, char **argv, int (*fn)(int, char **)) {
	std::vector<char *> sub_argv;
	sub_argv.reserve(static_cast<size_t>(argc));
	sub_argv.push_back(argv[0]);
	for (int i = 2; i < argc; ++i) {
		sub_argv.push_back(argv[i]);
	}
	return fn(static_cast<int>(sub_argv.size()), sub_argv.data());
}

int main(int argc, char **argv) {
	if (argc < 2) {
		usage(argv[0]);
		return 1;
	}

	std::string subcommand = argv[1];
	if (subcommand == "-h" || subcommand == "--help") {
		usage(argv[0]);
		return 0;
	}
	if (subcommand == "-o" || subcommand == "--output") {
		int first = 3;
		if (first < argc && std::string(argv[first]) == "--") ++first;
		if (first >= argc || !argv[2][0]) {
			usage(argv[0]);
			return 1;
		}
		return trace_make(argv + first, argv[2]);
	}
	if (subcommand == "trace") {
		return dispatch_subcommand(argc, argv, trace_main);
	}
	if (subcommand == "analyze") {
		return dispatch_subcommand(argc, argv, analyze_main);
	}

	std::cerr << "Error: unknown subcommand `" << subcommand << "`.\n\n";
	usage(argv[0]);
	return 1;
}
