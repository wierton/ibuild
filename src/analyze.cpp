// ibuild_analyze: analyze ibuild_trace JSON to produce dependency insights
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <map>
#include <iostream>
#include <fstream>
#include <sstream>
#include <algorithm>

#include "nlohmann/json.hpp"

using json = nlohmann::json;

namespace opt {
bool show_tops = false;
bool show_summary = false;
bool artifacts = false;
bool emit_make = false;
std::string targets;
std::string out_path;
std::string trace_path;
}

struct TraceElement {
	std::string executable;
	std::string cwd;
	std::vector<std::string> command;
	std::vector<std::string> environment;
	std::vector<std::string> readfiles;
	std::vector<std::string> writefiles;
};

static std::vector<TraceElement> read_trace(const std::string &path) {
	std::ifstream ifs(path, std::ios::in | std::ios::binary);
	if (!ifs.good()) {
		std::cerr << "Error: Failed to open trace file " << path << std::endl;
		exit(1);
	}
	json elements_json = json::parse(ifs);
	assert (elements_json.is_array());
	std::vector<TraceElement> elements;
	for (const json &element_json : elements_json) {
		TraceElement element;
		element.executable = element_json["EXE"];
		element.cwd = element_json["CWD"];
		element.command = element_json["COMMAND"].get<std::vector<std::string>>();
		element.environment = element_json["ENV"].get<std::vector<std::string>>();
		element.readfiles = element_json["READ_FILES"].get<std::vector<std::string>>();
		element.writefiles = element_json["WRITE_FILES"].get<std::vector<std::string>>();
		elements.push_back(element);
	}
	return elements;
}

static bool isSystemPath(const std::string &path) {
	return strncmp(&path[0], "/usr", std::min<int>(path.size(), 4)) == 0
	    || strncmp(&path[0], "/etc", std::min<int>(path.size(), 4)) == 0
	    || strncmp(&path[0], "/lib", std::min<int>(path.size(), 4)) == 0;
}

static std::string escape_if_needed(const std::string &s) {
	if (s.find_first_of(" \t\n\r\v\f") == std::string::npos) return s;
	return "\"" + s + "\"";
}

static void usage(const char *argv0) {
	std::cerr
		<< "Usage: " << argv0 << " [options] <trace.json>\n"
		<< "\nOptions:\n"
		<< "  -h, --help            Show this help and exit\n"
		<< "  -t, --show-tops       List top-level outputs (sinks of read->write)\n"
		<< "  -a, --artifacts       List written .so/.a and executable ELF files\n"
		<< "  -T, --target <path>   Select a target to analyze its build chain\n"
		<< "  -M, --emit-make       Emit Makefile dependency rules for --target\n"
		<< "  --summary             Emit Summary\n"
		<< "  -o, --output <path>   Write output to file (default: stdout)\n";
}

static bool parse_options(int argc, char **argv) {
	if (argc < 2) {
		usage(argv[0]);
		return false;
	}
	int idx = 1;
	for (; idx < argc; ++idx) {
		std::string a = argv[idx];
		if (a == "-h" || a == "--help") { usage(argv[0]); return false; }
		if (a == "-t" || a == "--show-tops") { opt::show_tops = true; continue; }
		if (a == "-a" || a == "--artifacts") { opt::artifacts = true; continue; }
		if (a == "-T" || a == "--target") {
			if (idx + 1 >= argc) { usage(argv[0]); return false; }
			opt::targets = argv[++idx];
			continue;
		}
		if (a == "-M" || a == "--emit-make") { opt::emit_make = true; continue; }
		if (a == "-o" || a == "--output") {
			if (idx + 1 >= argc) { usage(argv[0]); return false; }
			opt::out_path = argv[idx + 1];
			continue;
		}
		if (a == "--show-summary") {
			opt::show_summary = true;
			continue;
		}
		opt::trace_path = argv[idx];
	}
	return true;
}

static void show_tops(const std::vector<TraceElement> &trace) {
	std::set<std::string> readfiles, writefiles;
	for (const TraceElement &element : trace) {
		for (const std::string &writefile : element.writefiles) {
			writefiles.insert(writefile);
		}
		for (const std::string &readfile : element.readfiles) {
			readfiles.insert(readfile);
		}
	}

	for (const std::string &writefile : writefiles) {
		if (readfiles.find(writefile) == readfiles.end()) {
			std::cout << writefile << std::endl;
		}
	}
}

static void show_summary(const std::vector<TraceElement> &trace) {
	for (const TraceElement &element : trace) {
		std::cout << element.executable << "\n";
		std::cout << "<<<";
		for (const std::string &readfile : element.readfiles) {
			if (isSystemPath(readfile)) continue;
			std::cout << " " << readfile;
		}
		std::cout << "\n";
		std::cout << ">>>";
		for (const std::string &writefile : element.writefiles) {
			if (isSystemPath(writefile)) continue;
			std::cout << " " << writefile;
		}
		std::cout << "\n\n";
	}
}

static void emit_make(const std::vector<TraceElement> &trace) {
	for (const TraceElement &element : trace) {
		std::vector<std::string> readfiles, writefiles;
		for (const std::string &writefile : element.writefiles) {
			if (isSystemPath(writefile)) continue;
			writefiles.push_back(writefile);
		}

		for (const std::string &readfile : element.readfiles) {
			if (isSystemPath(readfile)) continue;
			if (std::find(writefiles.begin(), writefiles.end(), readfile) != writefiles.end())
			  continue;
			readfiles.push_back(readfile);
		}

		if (writefiles.size() == 0) continue;
		else if (writefiles.size() == 1)
		    std::cout << writefiles[0] << ":";
		else if (writefiles.size() > 1) {
		    std::cout << writefiles[0] << " \\\n";
			for (auto i = 1u; i < writefiles.size(); i ++) {
				std::cout << writefiles[i];
				if (i + 1 == writefiles.size())
					std::cout << " &:";
			    else
					std::cout << "\\\n";
			}
		}
	    
	    for (const std::string &readfile : readfiles) {
	        std::cout << " " << readfile;
	    }
	    std::cout << "\n";

		std::cout << "\t";
		std::cout << "cd " << element.cwd << " && \\\n\t";
		for (const std::string &arg : element.command) {
			std::cout << " " << escape_if_needed(arg);
		}
		std::cout << "\n\n";
	}
}

int main(int argc, char **argv) {
	if (!parse_options(argc, argv))
	  return 0;

	std::vector<TraceElement> trace = read_trace(opt::trace_path);
	if (opt::show_tops) show_tops(trace);
	if (opt::show_summary) show_summary(trace);
	if (opt::emit_make) emit_make(trace);
	return 0;
}