#pragma once

#include <string>
#include <vector>

struct TraceElement {
	std::string executable;
	std::string kind = "process";
	std::string cwd;
	std::string stdin_path, stdout_path;
	bool compiler_launcher = false;
	std::vector<std::string> command;
	std::vector<std::string> environment;
	std::vector<std::string> env_added;
	std::vector<std::string> env_removed;
	std::vector<std::string> env_changed;
	std::vector<std::string> readfiles;
	std::vector<std::string> writefiles;
	unsigned long long exec_ts_ms = 0;
};

int trace_main(int argc, char **argv);
int analyze_main(int argc, char **argv);
int trace_make(char **argv, const std::string &output);
int write_make(const std::vector<TraceElement> &trace, const std::string &output);
