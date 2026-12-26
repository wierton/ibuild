#pragma once

#include <string>
#include <unordered_set>
#include <vector>

static bool has_any_suffix(const std::string &s, const std::vector<std::string> &suffixes) {
	for (const std::string &suffix : suffixes) {
		if (s.size() >= suffix.size() &&
		    s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0) {
			return true;
		}
	}
	return false;
}

static bool is_source_arg(const std::string &arg) {
	static const std::vector<std::string> suffixes = {
		".c", ".cc", ".cpp", ".cxx", ".C", ".m", ".mm", ".s", ".S", ".cu", ".hip", ".cce"
	};
	return has_any_suffix(arg, suffixes);
}

static bool compiler_option_takes_value(const std::string &arg) {
	static const std::unordered_set<std::string> opts = {
		"-o", "-I", "-L", "-D", "-U", "-include", "-imacros", "-isystem",
		"-iquote", "-idirafter", "-iprefix", "-iwithprefix", "-iwithprefixbefore",
		"-MF", "-MT", "-MQ", "-x", "-std", "-arch", "-target", "-Xlinker",
		"-Xassembler", "-Xpreprocessor", "-Xclang", "-mllvm", "-B", "-specs"
	};
	return opts.find(arg) != opts.end();
}

// -x overrides suffix inference until the next language switch.
static bool consume_language(const std::vector<std::string> &args, size_t &i, bool &forced) {
	const auto &arg = args[i];
	if (arg == "-x" && i + 1 < args.size()) {
		forced = args[++i] != "none";
		return true;
	}
	if (arg.size() > 2 && arg.compare(0, 2, "-x") == 0) {
		forced = arg != "-xnone";
		return true;
	}
	return false;
}
