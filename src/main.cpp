#include <iostream>
#include <string>
#include <vector>

int trace_main(int argc, char **argv);
int analyze_main(int argc, char **argv);

static void usage(const char *argv0) {
	std::cerr
		<< "Usage: " << argv0 << " <subcommand> [options]\n"
		<< "\nSubcommands:\n"
		<< "  trace      Run a command and write a JSON build trace.\n"
		<< "  analyze    Analyze a JSON trace produced by `ibuild trace`.\n"
		<< "\nGlobal options:\n"
		<< "  -h, --help Show this help and exit.\n"
		<< "\nExamples:\n"
		<< "  " << argv0 << " trace -o trace.json -- cmake --build build -j\n"
		<< "  " << argv0 << " analyze --show-summary trace.json\n"
		<< "  " << argv0 << " analyze -M trace.json\n"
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
