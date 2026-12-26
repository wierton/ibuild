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
#include "compiler_args.h"
#include "trace.h"

using json = nlohmann::json;

namespace opt {
bool show_tops = false;
bool show_summary = false;
bool artifacts = false;
bool emit_make = false;
bool show_execs = false;
bool emit_compile_commands = false;
bool follow_cp = false;
std::vector<std::string> targets;
std::string deps_mode = "all";
std::string out_path;
std::string trace_path;
}

struct CopySourceMap {
	std::unordered_map<std::string, std::string> files;
	std::vector<std::pair<std::string, std::string> > dirs;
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
		if (element_json.find("KIND") != element_json.end()) {
			element.kind = element_json["KIND"].get<std::string>();
		}
		element.cwd = element_json["CWD"];
		element.compiler_launcher = element_json.value("COMPILER_LAUNCHER", false);
		element.stdin_path = element_json.value("STDIN_FILE", "");
		element.stdout_path = element_json.value("STDOUT_FILE", "");
		element.command = element_json["COMMAND"].get<std::vector<std::string>>();
		element.environment = element_json["ENV"].get<std::vector<std::string>>();
		// Optional fields for extended trace data
		if (element_json.find("ENV_ADDED") != element_json.end()) {
			element.env_added = element_json["ENV_ADDED"].get<std::vector<std::string>>();
		}
		if (element_json.find("ENV_REMOVED") != element_json.end()) {
			element.env_removed = element_json["ENV_REMOVED"].get<std::vector<std::string>>();
		}
		if (element_json.find("ENV_CHANGED") != element_json.end()) {
			element.env_changed = element_json["ENV_CHANGED"].get<std::vector<std::string>>();
		}
		if (element_json.find("EXEC_TS") != element_json.end()) {
			element.exec_ts_ms = element_json["EXEC_TS"].get<unsigned long long>();
		}
		element.readfiles = element_json["READ_FILES"].get<std::vector<std::string>>();
		element.writefiles = element_json["WRITE_FILES"].get<std::vector<std::string>>();
		elements.push_back(element);
	}
	return elements;
}

static bool isSystemPath(const std::string &path) {
	if (path.empty()) return false;
	return strncmp(&path[0], "/usr", std::min<int>(path.size(), 4)) == 0
	    || strncmp(&path[0], "/etc", std::min<int>(path.size(), 4)) == 0
	    || strncmp(&path[0], "/lib", std::min<int>(path.size(), 4)) == 0
	    || strncmp(&path[0], "/tmp", std::min<int>(path.size(), 4)) == 0
	    || strncmp(&path[0], "/run", std::min<int>(path.size(), 4)) == 0
	    || strncmp(&path[0], "/proc", std::min<int>(path.size(), 5)) == 0
	    || path.find("/.cache/ccache/") != std::string::npos;
}

static std::string basename_of(const std::string &p) {
	auto pos = p.find_last_of('/');
	if (pos == std::string::npos) return p;
	if (pos + 1 >= p.size()) return std::string();
	return p.substr(pos + 1);
}

static bool is_absolute_path(const std::string &p) {
	return !p.empty() && p[0] == '/';
}

static std::string join_path(const std::string &base, const std::string &path) {
	if (path.empty() || is_absolute_path(path)) return path;
	if (base.empty() || base == "/") return "/" + path;
	std::string clean_base = base;
	while (clean_base.size() > 1 && clean_base[clean_base.size() - 1] == '/') {
		clean_base.resize(clean_base.size() - 1);
	}
	return clean_base + "/" + path;
}

static std::string absolute_arg_path(const std::string &cwd, const std::string &arg) {
	return join_path(cwd, arg);
}

static bool is_cp_command(const TraceElement &element) {
	if (basename_of(element.executable) == "cp") return true;
	if (!element.command.empty() && basename_of(element.command[0]) == "cp") return true;
	return false;
}

static bool path_is_dir(const std::string &path) {
	struct stat st{};
	return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

static bool path_has_trailing_slash(const std::string &path) {
	return !path.empty() && path[path.size() - 1] == '/';
}

// Skip temporary I/O produced by CMake's compiler/ABI detection and try-compile phases
static bool isCMakeProbePath(const std::string &path) {
	const std::string base = basename_of(path);
	// Common probe file basenames
	if (base == "CMakeCCompilerId.c") return true;
	if (base == "CMakeCXXCompilerId.cpp") return true;
	if (base == "CMakeCXXCompilerABI.cpp") return true;
	if (base == "feature_tests.c" || base == "feature_tests.cxx") return true;
	if (base.rfind("CMakeDetermineCompilerABI", 0) == 0) return true;
	if (base.rfind("CMakeTest", 0) == 0) return true; // e.g., CMakeTestCCompiler.c
	if (base.find("CompilerId") != std::string::npos) return true; // e.g., a.out in CompilerId*

	// Directory patterns inside CMake internals
	if (path.find("/CMakeFiles/") != std::string::npos) {
		if (path.find("/CompilerId") != std::string::npos) return true;
		if (path.find("/CMakeScratch/") != std::string::npos) return true;
		if (path.find("TryCompile") != std::string::npos) return true;
		if (path.find("/CMakeTmp/") != std::string::npos) return true;
		// Versioned CMakeFiles internals: CMakeFiles/3.x/
		size_t p = path.find("/CMakeFiles/");
		if (p != std::string::npos) {
			size_t start = p + std::strlen("/CMakeFiles/");
			if (start < path.size() && std::isdigit(static_cast<unsigned char>(path[start])))
				return true;
		}
	}
	return false;
}

static bool isCMakeExecutable(const std::string &exe) {
	const std::string base = basename_of(exe);
	return (base == "cmake" || base == "cmake3");
}

// Keep explicit file operations and install scripts, excluding build orchestration.
static bool isCMakeFileOperation(const TraceElement &element) {
	if (!isCMakeExecutable(element.executable)) return false;
	if (element.command.size() >= 3 && element.command[1] == "-E") {
		static const std::set<std::string> ops = {
			"copy", "copy_if_different", "copy_directory", "create_symlink", "create_hardlink"
		};
		return ops.count(element.command[2]) != 0;
	}
	for (size_t i = 0; i < element.command.size(); ++i) {
		if (element.command[i] == "-P" && i + 1 < element.command.size()) {
			if (basename_of(element.command[i + 1]) == "cmake_install.cmake") {
				return true;
			}
		}
	}
	return false;
}

static bool isCMakeProbeInvocation(const TraceElement &element) {
	if (isCMakeProbePath(element.cwd)) return true;
	for (const std::string &arg : element.command) {
		if (isCMakeProbePath(arg)) return true;
	}
	for (const std::string &readfile : element.readfiles) {
		if (isCMakeProbePath(readfile)) return true;
	}
	for (const std::string &writefile : element.writefiles) {
		if (isCMakeProbePath(writefile)) return true;
	}
	return false;
}

// Make parses target and prerequisite names itself, before invoking a shell.
static std::string make_path(const std::string &s) {
	std::string escaped;
	for (char c : s) {
		if (c == ' ' || c == '\t' || c == '#' || c == ':') escaped += '\\';
		if (c == '$') escaped += '$';
		escaped += c;
	}
	return escaped;
}

static std::string recipe_arg(const std::string &s) {
	if (!s.empty() && s.find_first_not_of(
	    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./,+-:=@") == std::string::npos)
		return s;
	std::string quoted = "'";
	for (char c : s) {
		if (c == '$') quoted += "$$";
		else if (c == '\'') quoted += "'\\''";
		else quoted += c;
	}
	return quoted + "'";
}

static std::string resolve_copy_source_once(const CopySourceMap &copy_sources, const std::string &path) {
	auto it = copy_sources.files.find(path);
	if (it != copy_sources.files.end()) return it->second;

	size_t best_len = 0;
	std::string best;
	for (const auto &entry : copy_sources.dirs) {
		const std::string &dst_dir = entry.first;
		if (path.size() <= dst_dir.size()) continue;
		if (path.compare(0, dst_dir.size(), dst_dir) != 0) continue;
		if (path[dst_dir.size()] != '/') continue;
		if (dst_dir.size() <= best_len) continue;
		best_len = dst_dir.size();
		best = join_path(entry.second, path.substr(dst_dir.size() + 1));
	}
	return best.empty() ? path : best;
}

static std::string resolve_copy_source(
	const CopySourceMap &copy_sources,
	const std::string &path) {
	std::string cur = path;
	std::set<std::string> seen;
	for (;;) {
		if (seen.find(cur) != seen.end()) return cur;
		seen.insert(cur);
		const std::string next = resolve_copy_source_once(copy_sources, cur);
		if (next == cur) return cur;
		cur = next;
	}
}

static CopySourceMap
build_copy_source_map(const std::vector<TraceElement> &trace) {
	CopySourceMap copy_sources;

	auto append_unique = [](std::vector<std::string> &v, const std::string &s) {
		if (std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s);
	};
	auto add_copy = [&](const std::string &dst, const std::string &src) {
		if (!dst.empty() && !src.empty() && dst != src) copy_sources.files[dst] = src;
	};
	auto add_dir_copy = [&](const std::string &dst, const std::string &src) {
		if (dst.empty() || src.empty() || dst == src) return;
		copy_sources.dirs.push_back(std::make_pair(dst, src));
	};

	for (const TraceElement &element : trace) {
		if (!is_cp_command(element)) continue;

		std::vector<std::string> positional;
		std::string target_dir;
		bool force_file_target = false;
		bool recursive = false;
		for (size_t i = 1; i < element.command.size(); ++i) {
			const std::string &arg = element.command[i];
			if (arg.empty()) continue;
			if (arg == "--") {
				for (++i; i < element.command.size(); ++i) {
					positional.push_back(element.command[i]);
				}
				break;
			}
			if (arg == "-t" || arg == "--target-directory") {
				if (i + 1 < element.command.size()) target_dir = element.command[++i];
				continue;
			}
			if (arg.rfind("--target-directory=", 0) == 0) {
				target_dir = arg.substr(std::strlen("--target-directory="));
				continue;
			}
			if (arg == "-T" || arg == "--no-target-directory") {
				force_file_target = true;
				continue;
			}
			if (arg == "-r" || arg == "-R" || arg == "-a" ||
			    arg == "--recursive" || arg == "--archive") {
				recursive = true;
				continue;
			}
			if (arg.size() > 1 && arg[0] == '-' && arg[1] != '-' &&
			    (arg.find('r') != std::string::npos ||
			     arg.find('R') != std::string::npos ||
			     arg.find('a') != std::string::npos)) {
				recursive = true;
				continue;
			}
			if (arg.rfind("-t", 0) == 0 && arg.size() > 2) {
				target_dir = arg.substr(2);
				continue;
			}
			if (arg[0] == '-') continue;
			positional.push_back(arg);
		}

		if (!target_dir.empty()) {
			const std::string abs_target_dir = absolute_arg_path(element.cwd, target_dir);
			for (const std::string &src_arg : positional) {
				const std::string src = absolute_arg_path(element.cwd, src_arg);
				const std::string dst = join_path(abs_target_dir, basename_of(src_arg));
				if (path_is_dir(src)) add_dir_copy(dst, src);
				else add_copy(dst, src);
			}
			continue;
		}
		if (positional.size() >= 2) {
			const std::string dst_arg = positional.back();
			const std::string dst = absolute_arg_path(element.cwd, dst_arg);
			const bool dst_is_dir = !force_file_target &&
				(positional.size() > 2 || path_has_trailing_slash(dst_arg) ||
				 (!recursive && path_is_dir(dst)));
			for (size_t i = 0; i + 1 < positional.size(); ++i) {
				const std::string src = absolute_arg_path(element.cwd, positional[i]);
				const std::string mapped_dst = dst_is_dir ? join_path(dst, basename_of(positional[i])) : dst;
				if (path_is_dir(src)) add_dir_copy(mapped_dst, src);
				else add_copy(mapped_dst, src);
			}
			continue;
		}

		std::vector<std::string> reads;
		std::vector<std::string> writes;
		for (const std::string &readfile : element.readfiles) {
			if (isSystemPath(readfile)) continue;
			if (isCMakeProbePath(readfile)) continue;
			append_unique(reads, readfile);
		}
		for (const std::string &writefile : element.writefiles) {
			if (isSystemPath(writefile)) continue;
			if (isCMakeProbePath(writefile)) continue;
			append_unique(writes, writefile);
		}

		if (reads.empty() || writes.empty()) continue;
		if (reads.size() == 1) {
			for (const std::string &writefile : writes) {
				add_copy(writefile, reads[0]);
			}
			continue;
		}

		for (const std::string &writefile : writes) {
			const std::string write_base = basename_of(writefile);
			for (const std::string &readfile : reads) {
				if (writefile == readfile) continue;
				if (basename_of(readfile) == write_base) {
					add_copy(writefile, readfile);
					break;
				}
			}
		}
	}

	for (auto &entry : copy_sources.files) {
		entry.second = resolve_copy_source(copy_sources, entry.second);
	}
	for (auto &entry : copy_sources.dirs) {
		entry.second = resolve_copy_source(copy_sources, entry.second);
	}
	return copy_sources;
}

// Escape a string for safe inclusion inside a single double-quoted shell argument.
// Escapes: backslash, double-quote, dollar, backtick, and newlines as \n.
static std::string escape_for_double_quotes(const std::string &s) {
	std::string out;
	out.reserve(s.size());
	bool has_space = false;
	for (char c : s) {
		switch (c) {
			case '\\': out += "\\\\"; break;
			case '"':  out += "\\\""; break;
			case '$':  out += "\\$"; break;
			case '`':  out += "\\`"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			case ' ': has_space = true; out += " "; break;
			default:   out += c; break;
		}
	}
	if (has_space) out = "\"" + out + "\"";
	return out;
}

// Parse environment vector of "KEY=VALUE" into a map
static std::unordered_map<std::string, std::string>
env_vec_to_map(const std::vector<std::string> &envv) {
	std::unordered_map<std::string, std::string> m;
	m.reserve(envv.size());
	for (const std::string &kv : envv) {
		auto pos = kv.find('=');
		if (pos == std::string::npos) {
			// KEY without '=', treat as empty value
			m.emplace(kv, std::string());
		} else {
			std::string k = kv.substr(0, pos);
			std::string v = kv.substr(pos + 1);
			m.emplace(std::move(k), std::move(v));
		}
	}
	return m;
}

static void usage(const char *argv0) {
	std::cerr
		<< "Usage: " << argv0 << " analyze [options] [trace.json]\n"
		<< "\nAnalyze JSON produced by `ibuild trace`.\n"
		<< "When no trace path is provided, reads compile.json.\n"
		<< "\nOptions:\n"
		<< "  -h, --help            Show this help and exit.\n"
		<< "  -t, --show-tops       List top-level outputs (sinks of read->write).\n"
		<< "      --show-execs      Show commands sorted by EXEC_TS as replayable lines.\n"
		<< "      --show-summary    Show each command with non-system reads and writes.\n"
		<< "      --compile-commands\n"
		<< "                         Generate compile_commands.json from compile entries.\n"
		<< "      --follow-cp       Resolve dependencies and compile command source files\n"
		<< "                         through cp-produced intermediate files.\n"
		<< "  -a, --artifacts       List written .so/.a and executable ELF files. (reserved)\n"
		<< "  -T, --target <path>   Emit only this target's build chain. May be repeated;\n"
		<< "                         comma-separated target lists are also accepted.\n"
		<< "      --deps <mode>     Target expansion mode: all (default) or direct.\n"
		<< "  -M, --emit-make       Emit Makefile dependency rules. This is the default\n"
		<< "                         when no display option is specified.\n"
		<< "  -o, --output <path>   Write output to file instead of stdout. For\n"
		<< "                         --compile-commands, default is compile_commands.json.\n"
		<< "\nCommand grouping:\n"
		<< "  `ibuild trace` emits KIND=compile for gcc/g++/clang/clang++/cc/c++ driver\n"
		<< "  commands and folds internal compiler child processes into that one entry.\n";
}

static bool parse_options(int argc, char **argv) {
	int idx = 1;
	auto add_targets = [](const std::string &value) {
		size_t start = 0;
		while (start <= value.size()) {
			size_t comma = value.find(',', start);
			std::string item = comma == std::string::npos ? value.substr(start) : value.substr(start, comma - start);
			if (!item.empty()) opt::targets.push_back(item);
			if (comma == std::string::npos) break;
			start = comma + 1;
		}
	};
	for (; idx < argc; ++idx) {
		std::string a = argv[idx];
		if (a == "-h" || a == "--help") { usage(argv[0]); return false; }
		if (a == "-t" || a == "--show-tops") { opt::show_tops = true; continue; }
		if (a == "-a" || a == "--artifacts") { opt::artifacts = true; continue; }
		if (a == "-T" || a == "--target") {
			if (idx + 1 >= argc) { usage(argv[0]); return false; }
			add_targets(argv[++idx]);
			continue;
		}
		if (a == "--deps") {
			if (idx + 1 >= argc) { usage(argv[0]); return false; }
			opt::deps_mode = argv[++idx];
			if (opt::deps_mode != "all" && opt::deps_mode != "direct") {
				std::cerr << "Error: --deps must be `all` or `direct`\n";
				return false;
			}
			continue;
		}
		if (a == "-M" || a == "--emit-make") { opt::emit_make = true; continue; }
		if (a == "-o" || a == "--output") {
			if (idx + 1 >= argc) { usage(argv[0]); return false; }
			opt::out_path = argv[++idx];
			continue;
		}
		if (a == "--show-execs") {
			opt::show_execs = true;
			continue;
		}
		if (a == "--show-summary") {
			opt::show_summary = true;
			continue;
		}
		if (a == "--compile-commands") {
			opt::emit_compile_commands = true;
			continue;
		}
		if (a == "--follow-cp" || a == "--resolve-cp") {
			opt::follow_cp = true;
			continue;
		}
		opt::trace_path = argv[idx];
	}
	if (opt::trace_path.empty()) {
		opt::trace_path = "compile.json";
	}
	return true;
}

static bool is_command_empty(const std::vector<std::string> &cmd) {
	if (cmd.empty()) return true;
	for (const auto &s : cmd) {
		if (!s.empty()) return false;
	}
	return true;
}

static std::vector<size_t> compile_source_arg_indices(const TraceElement &element) {
	std::vector<size_t> indices;
	bool forced = false;
	for (size_t i = 1; i < element.command.size(); ++i) {
		const std::string &arg = element.command[i];
		if (arg.empty()) continue;
		if (arg == "-o" && i + 1 < element.command.size()) { ++i; continue; }
		if (arg.rfind("-o", 0) == 0 && arg.size() > 2) continue;
		if (consume_language(element.command, i, forced)) continue;
		if (compiler_option_takes_value(arg)) {
			if (i + 1 < element.command.size()) ++i;
			continue;
		}
		if (arg[0] == '-') continue;
		if (forced || is_source_arg(arg)) indices.push_back(i);
	}
	return indices;
}

static std::string first_compile_output(const TraceElement &element) {
	for (const std::string &writefile : element.writefiles) {
		if (isSystemPath(writefile)) continue;
		if (isCMakeProbePath(writefile)) continue;
		return writefile;
	}
	return std::string();
}

static void show_execs(std::vector<TraceElement> trace) {
	// Sort by EXEC_TS ascending; stable for identical timestamps
	std::stable_sort(trace.begin(), trace.end(), [](const TraceElement &a, const TraceElement &b) {
		return a.exec_ts_ms < b.exec_ts_ms;
	});
	std::unordered_map<std::string, std::string> prev_env_map;
	bool has_prev_env = false;
	std::string prev_cwd;
	bool has_prev_cwd = false;
	for (const TraceElement &e : trace) {
		if (is_command_empty(e.command)) continue; // 忽略空命令
		// Environment differential output vs previous command's full env
		const auto curr_env_map = env_vec_to_map(e.environment);
		if (!has_prev_env) {
			// For the first command, keep the original behavior using provided diffs
			for (const std::string &kv : e.env_added) {
				std::cout << "set " << escape_for_double_quotes(kv) << "\n";
			}
			for (const std::string &kv : e.env_changed) {
				std::cout << "set " << escape_for_double_quotes(kv) << "\n";
			}
			for (const std::string &k : e.env_removed) {
				std::cout << "unset " << escape_for_double_quotes(k) << "\n";
			}
		} else {
			// Added or changed keys relative to previous command
			for (const auto &entry : curr_env_map) {
				const std::string &key = entry.first;
				const std::string &val = entry.second;
				auto it = prev_env_map.find(key);
				if (it == prev_env_map.end()) {
					std::string kv = key + "=" + val;
					std::cout << "set " << escape_for_double_quotes(kv) << "\n";
				} else if (it->second != val) {
					std::string kv = key + "=" + val;
					std::cout << "set " << escape_for_double_quotes(kv) << "\n";
				}
			}
			// Removed keys relative to previous command
			for (const auto &entry : prev_env_map) {
				const std::string &key = entry.first;
				if (curr_env_map.find(key) == curr_env_map.end()) {
					std::cout << "unset " << escape_for_double_quotes(key) << "\n";
				}
			}
		}
		// cd CWD only when changed vs previous command
		if (!has_prev_cwd || e.cwd != prev_cwd) {
			std::cout << "cd " << escape_for_double_quotes(e.cwd) << "\n";
		}
		// COMMAND (escape each item then join with space)
		std::ostringstream joined;
		bool first = true;
		for (const std::string &arg : e.command) {
			if (!first) joined << ' ';
			first = false;
			joined << escape_for_double_quotes(arg);
		}
		std::cout << joined.str() << "\n\n";
		// Update previous env snapshot
		prev_env_map = curr_env_map;
		has_prev_env = true;
		// Update previous cwd snapshot
		prev_cwd = e.cwd;
		has_prev_cwd = true;
	}
}

static void show_tops(const std::vector<TraceElement> &trace) {
	std::set<std::string> readfiles, writefiles;
	for (const TraceElement &element : trace) {
		const bool isCMake = isCMakeExecutable(element.executable);
		const bool isFileOperation = isCMakeFileOperation(element);
		for (const std::string &writefile : element.writefiles) {
			if (isCMakeProbePath(writefile)) continue;
			if (isCMake && !isFileOperation) continue;
			writefiles.insert(writefile);
		}
		for (const std::string &readfile : element.readfiles) {
			if (isCMakeProbePath(readfile)) continue;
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
		std::cout << element.executable;
		if (!element.kind.empty()) std::cout << " [" << element.kind << "]";
		std::cout << "\n";
		std::cout << "<<<";
		for (const std::string &readfile : element.readfiles) {
			if (isSystemPath(readfile)) continue;
			if (isCMakeProbePath(readfile)) continue;
			std::cout << " " << readfile;
		}
		std::cout << "\n";
		std::cout << ">>>";
		const bool isCMake = isCMakeExecutable(element.executable);
		const bool isFileOperation = isCMakeFileOperation(element);
		for (const std::string &writefile : element.writefiles) {
			if (isSystemPath(writefile)) continue;
			if (isCMakeProbePath(writefile)) continue;
			if (isCMake && !isFileOperation) continue;
			std::cout << " " << writefile;
		}
		std::cout << "\n\n";
	}
}

// A link run from a sibling directory may refer to an object as ../obj/x.o.
// Resolve the parent only, so an output symlink keeps its own Make rule.
static std::string make_file_name(const std::string &path) {
	if (!is_absolute_path(path) || (path.find("/../") == std::string::npos &&
	    path.find("/./") == std::string::npos && path.find("//") == std::string::npos))
		return path;
	const auto slash = path.rfind('/');
	char *parent = realpath(path.substr(0, slash).c_str(), nullptr);
	if (!parent) return path;
	const std::string result = join_path(parent, path.substr(slash + 1));
	free(parent);
	return result;
}

static void emit_make(const std::vector<TraceElement> &trace) {
	int count = 0;
	struct Rule {
		std::vector<std::string> targets;
		std::vector<std::string> deps;
		std::vector<const TraceElement*> commands;
	};
	std::vector<Rule> rules;
	std::unordered_map<std::string, size_t> primary_to_rule;
	const CopySourceMap copy_sources = opt::follow_cp ? build_copy_source_map(trace) : CopySourceMap();

	auto append_unique = [](std::vector<std::string> &v, const std::string &s) {
		if (std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s);
	};

	for (const TraceElement &element : trace) {
		std::vector<std::string> readfiles, writefiles;
		const bool isCMake = isCMakeExecutable(element.executable);
		const bool isFileOperation = isCMakeFileOperation(element);
		if (isCMake && !isFileOperation) continue;
		if (isCMakeProbeInvocation(element)) continue;
		for (const std::string &writefile : element.writefiles) {
			if (isSystemPath(writefile)) continue;
			if (isCMakeProbePath(writefile)) continue;
			append_unique(writefiles, make_file_name(join_path(element.cwd, writefile)));
		}

		for (const std::string &readfile : element.readfiles) {
			if (isSystemPath(readfile)) continue;
			if (isCMakeProbePath(readfile)) continue;
			const std::string dep = make_file_name(readfile);
			if (std::find(writefiles.begin(), writefiles.end(), dep) != writefiles.end())
			  continue;
			append_unique(readfiles, dep);
		}

		if (writefiles.size() == 0) continue;

		const std::string primary = writefiles[0];
		auto it = primary_to_rule.find(primary);
		if (it == primary_to_rule.end()) {
			Rule rule;
			rule.targets = writefiles;
			rule.deps = readfiles;
			rule.commands.push_back(&element);
			primary_to_rule[primary] = rules.size();
			rules.push_back(rule);
		} else {
			Rule &rule = rules[it->second];
			for (const std::string &w : writefiles) append_unique(rule.targets, w);
			for (const std::string &r : readfiles) append_unique(rule.deps, r);
			rule.commands.push_back(&element);
		}
	}

	std::unordered_map<std::string, size_t> target_to_rule;
	for (size_t i = 0; i < rules.size(); ++i) {
		for (const std::string &target : rules[i].targets) {
			target_to_rule[target] = i;
		}
	}

	// Generated tools have to be linked before the commands that run them.
	for (size_t i = 0; i < rules.size(); ++i) {
		for (const auto *command : rules[i].commands) {
			const auto tool = target_to_rule.find(command->executable);
			if (tool != target_to_rule.end() && tool->second != i)
				append_unique(rules[i].deps, tool->first);
		}
	}

	auto target_matches = [](const std::string &actual, const std::string &requested) {
		if (actual == requested) return true;
		if (basename_of(actual) == requested) return true;
		return actual.size() > requested.size() &&
		       actual.compare(actual.size() - requested.size(), requested.size(), requested) == 0 &&
		       actual[actual.size() - requested.size() - 1] == '/';
	};
	auto append_index_unique = [](std::vector<size_t> &v, size_t idx) {
		if (std::find(v.begin(), v.end(), idx) == v.end()) v.push_back(idx);
	};
	auto find_producer = [&](const std::string &path, size_t &idx) {
		auto it = target_to_rule.find(path);
		if (it != target_to_rule.end()) {
			idx = it->second;
			return true;
		}
		// Absolute prerequisites have a single possible producer. Most
		// headers are source files and miss the index on every compilation.
		if (is_absolute_path(path)) return false;
		for (const auto &entry : target_to_rule) {
			if (target_matches(entry.first, path)) {
				idx = entry.second;
				return true;
			}
		}
		return false;
	};

	std::vector<size_t> selected_rules;
	if (opt::targets.empty()) {
		for (size_t i = 0; i < rules.size(); ++i) selected_rules.push_back(i);
	} else {
		std::vector<size_t> queue;
		for (const auto &name : opt::targets) {
			const auto requested = make_file_name(name);
			bool found = false;
			for (size_t i = 0; i < rules.size(); ++i) {
				for (const std::string &target : rules[i].targets) {
					if (!target_matches(target, requested)) continue;
					append_index_unique(selected_rules, i);
					append_index_unique(queue, i);
					found = true;
				}
			}
			if (!found) {
				std::cerr << "Warning: target not found in trace: " << requested << "\n";
			}
		}

		if (opt::deps_mode == "all") {
			for (size_t q = 0; q < queue.size(); ++q) {
				const Rule &rule = rules[queue[q]];
				for (const std::string &dep : rule.deps) {
					size_t dep_idx = 0;
					if (!find_producer(dep, dep_idx)) continue;
					if (std::find(selected_rules.begin(), selected_rules.end(), dep_idx) == selected_rules.end()) {
						selected_rules.push_back(dep_idx);
						queue.push_back(dep_idx);
					}
				}
			}
		}
	}

	for (size_t rule_idx : selected_rules) {
		Rule &rule = rules[rule_idx];
		std::stable_sort(rule.commands.begin(), rule.commands.end(),
			[](const TraceElement *a, const TraceElement *b) {
				return a->exec_ts_ms < b->exec_ts_ms;
			});
		if (rule.targets.size() == 1)
		    std::cout << make_path(rule.targets[0]) << ":";
		else if (rule.targets.size() > 1) {
		    std::cout << make_path(rule.targets[0]) << " \\\n";
			for (auto i = 1u; i < rule.targets.size(); i ++) {
				std::cout << make_path(rule.targets[i]);
				if (i + 1 == rule.targets.size())
					std::cout << " &:";
				else
					std::cout << "\\\n";
			}
		}
	    
		// Keep the original source as a normal prerequisite. Recreate the
		// intermediate path before running the unmodified compiler command.
		std::vector<std::string> copies;
		for (const auto &dep : rule.deps) {
			const auto src = opt::follow_cp ? resolve_copy_source(copy_sources, dep) : dep;
			std::cout << " " << make_path(src);
			if (src != dep && target_to_rule.count(dep)) copies.push_back(dep);
		}
		if (!copies.empty()) std::cout << " |";
		for (const auto &dep : copies) std::cout << " " << make_path(dep);
		std::cout << "\n";

		// Prepare output directories (deduplicated)
		auto dirname_of = [](const std::string &p) -> std::string {
			auto pos = p.find_last_of('/');
			if (pos == std::string::npos) return std::string();
			if (pos == 0) return std::string("/");
			return p.substr(0, pos);
		};
		std::set<std::string> outDirs;
		for (const std::string &w : rule.targets) {
			std::string dir = dirname_of(w);
			if (!dir.empty()) outDirs.insert(dir);
		}
		for (const std::string &d : outDirs) {
			std::cout << "\t@" << "mkdir -p " << recipe_arg(d) << "\n";
		}
		for (const TraceElement *element : rule.commands) {
			// Command
			std::cout << "\t";
			std::cout << "echo Compiling step " << (count ++) << " && ";
			std::cout << "cd " << recipe_arg(element->cwd) << " && ";
			if (element->command.size() > 0) {
				const auto &args = element->command;
				std::cout << " " << recipe_arg(args.front());
				// mkdir above may have created a previously absent destination.
				// Match a direct directory copy by its observed file layout.
				if (is_cp_command(*element) && args.size() >= 3) {
					const auto src = absolute_arg_path(element->cwd, args[args.size()-2]);
					const auto dst = absolute_arg_path(element->cwd, args.back());
					if (path_is_dir(src) && !path_has_trailing_slash(args.back())) {
						for (const auto &file : element->readfiles) {
							if (file.compare(0, src.size()+1, src + "/") != 0) continue;
							const auto out = dst + file.substr(src.size());
							if (std::find(element->writefiles.begin(), element->writefiles.end(), out)
							    == element->writefiles.end()) continue;
							std::cout << " -T";
							break;
						}
					}
				}
				for (size_t i = 1; i < args.size(); ++i)
					std::cout << " " << recipe_arg(args[i]);
			} else {
				std::cout << "touch ";
				for (const std::string &w : rule.targets) {
					std::cout << " " << recipe_arg(w);
				}
			}
			if (!element->stdin_path.empty())
				std::cout << " < " << recipe_arg(element->stdin_path);
			if (!element->stdout_path.empty())
				std::cout << " > " << recipe_arg(element->stdout_path);
			std::cout << "\n";
		}
		std::cout << "\n";
	}
}

static void emit_compile_commands(const std::vector<TraceElement> &trace) {
	json database = json::array();
	const CopySourceMap copy_sources = opt::follow_cp ? build_copy_source_map(trace) : CopySourceMap();

	for (const TraceElement &element : trace) {
		if (element.kind != "compile") continue;
		if (isCMakeProbeInvocation(element)) continue;
		if (element.command.empty()) continue;

		const std::string output = first_compile_output(element);
		// Preprocessors launched by compiler caches can write only temporary files.
		if (output.empty() && !element.writefiles.empty() &&
		    std::find(element.command.begin(), element.command.end(), "-E") != element.command.end())
			continue;

		const std::vector<size_t> source_indices = compile_source_arg_indices(element);
		if (source_indices.empty()) continue;

		for (size_t source_index : source_indices) {
			std::vector<std::string> args = element.command;
			const std::string source_path = absolute_arg_path(element.cwd, args[source_index]);
			const std::string resolved_source =
				opt::follow_cp ? resolve_copy_source(copy_sources, source_path) : source_path;
			if (opt::follow_cp && resolved_source != source_path) {
				args[source_index] = resolved_source;
			}

			json entry;
			entry["directory"] = element.cwd;
			entry["file"] = resolved_source;
			// Keep the launcher for Make replay, but expose the driver to tooling.
			if (element.compiler_launcher && args.size() > 1) args.erase(args.begin());
			entry["arguments"] = args;
			if (!output.empty()) entry["output"] = output;
			database.push_back(entry);
		}
	}

	std::cout << database.dump(2) << "\n";
}

static int write_analysis(const std::vector<TraceElement> &trace) {
	if (!opt::show_execs && !opt::show_tops && !opt::show_summary &&
	    !opt::emit_compile_commands && !opt::emit_make) {
		opt::emit_make = true;
	}

	if (opt::emit_compile_commands && opt::out_path.empty()) {
		opt::out_path = "compile_commands.json";
	}

	std::ofstream out_file;
	std::streambuf *old_cout = nullptr;
	if (!opt::out_path.empty() && opt::out_path != "-") {
		out_file.open(opt::out_path, std::ios::out | std::ios::binary | std::ios::trunc);
		if (!out_file.good()) {
			std::cerr << "Error: Failed to open output file " << opt::out_path << std::endl;
			return 1;
		}
		old_cout = std::cout.rdbuf(out_file.rdbuf());
	}

	if (opt::show_execs) show_execs(trace);
	if (opt::show_tops) show_tops(trace);
	if (opt::show_summary) show_summary(trace);
	if (opt::emit_compile_commands) emit_compile_commands(trace);
	if (opt::emit_make) emit_make(trace);
	std::cout.flush();
	const bool failed = !std::cout;
	if (old_cout) std::cout.rdbuf(old_cout);
	if (failed) {
		std::cerr << "Error writing " << opt::out_path << "\n";
		return 1;
	}
	return 0;
}

int write_make(const std::vector<TraceElement> &trace, const std::string &output) {
	opt::out_path = output;
	opt::emit_make = true;
	return write_analysis(trace);
}

int analyze_main(int argc, char **argv) {
	if (!parse_options(argc, argv))
	  return 0;

	std::vector<TraceElement> trace = read_trace(opt::trace_path);
	return write_analysis(trace);
}
